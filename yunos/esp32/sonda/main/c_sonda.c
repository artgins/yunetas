/****************************************************************************
 *          c_sonda.c
 *          Sonda GClass.
 *
 *          Read a temperature probe (PT1000) and send the readings to a gate
 *
 *          The probe is the lower half of a voltage divider, and an ADS1115
 *          (an ADC with I2C) measures its voltage:
 *
 *              3.3V ---[ divider_ohms ]---+---[ PT1000 ]--- GND
 *                                         |
 *                                     AIN0 of the ADS1115
 *
 *          This gobj is the default service of the yuno. The yuno plays it
 *          when it has network and time, and pauses it when the network is
 *          lost: mt_play() opens the connections and mt_pause() closes them.
 *
 *          The FSM:
 *
 *              ST_DISCONNECTED     waiting for the gate
 *              ST_SESSION          connected: a reading each timeout_reading
 *
 *          A reading is a POST with this json, and the gate answers
 *          {"status": 0}:
 *
 *              {
 *                  "id": "ESP32-...",          uuid of the device
 *                  "event": "trace",
 *                  "t": 1798888909,            time of the message
 *                  "tm": 1798888909,           time of the reading
 *                  "temperature": 21.5,        Celsius; null with no probe
 *                  "voltage": 0.62,
 *                  "pt": 1083.7,               ohms of the probe
 *                  "free_mem": 170000,
 *                  "device_type": "esp_sonda"
 *              }
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>

#include <esp_system.h>
#include <i2cdev.h>
#include <ads111x.h>

#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <kwid.h>
#include <command_parser.h>
#include <msg_ievent.h>
#include <c_prot_http_cl.h>
#include "c_sonda.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SUPPLY_VOLTAGE      3.3
#define ADC_GAIN            ADS111X_GAIN_4V096  // +-4.096V
#define PT1000_FIRST_DEGREE (-200)

/*
 *  Ohms of a PT1000 at each degree, from -200 to +179 Celsius
 */
PRIVATE const double pt1000_ohms[] = {
    185.20,189.52,193.84,198.15,202.47,206.77,211.08,215.38,219.67,223.97,
    228.25,232.54,236.82,241.10,245.38,249.65,253.92,258.19,262.45,266.71,
    270.96,275.22,279.47,283.71,287.96,292.20,296.43,300.67,304.90,309.13,
    313.35,317.57,321.79,326.01,330.22,334.43,338.64,342.84,347.04,351.24,
    355.43,359.63,363.82,368.00,372.19,376.37,380.55,384.72,388.89,393.06,
    397.23,401.40,405.56,409.72,413.88,418.03,422.18,426.33,430.48,434.62,
    438.76,442.90,447.04,451.17,455.31,459.44,463.56,467.69,471.81,475.93,
    480.05,484.16,488.28,492.39,496.49,500.60,504.70,508.81,512.91,517.00,
    521.10,525.19,529.28,533.37,537.46,541.54,545.62,549.70,553.78,557.86,
    561.93,566.00,570.07,574.14,578.21,582.27,586.33,590.39,594.45,598.50,
    602.56,606.61,610.66,614.71,618.76,622.80,626.84,630.88,634.92,638.96,
    643.00,647.03,651.06,655.09,659.12,663.15,667.17,671.20,675.22,679.24,
    683.25,687.27,691.29,695.30,699.31,703.32,707.33,711.34,715.34,719.34,
    723.35,727.35,731.34,735.34,739.34,743.33,747.32,751.31,755.30,759.29,
    763.28,767.26,771.25,775.23,779.21,783.19,787.17,791.14,795.12,799.09,
    803.06,807.03,811.00,814.97,818.94,822.90,826.87,830.83,834.79,838.75,
    842.71,846.66,850.62,854.57,858.53,862.48,866.43,870.38,874.32,878.27,
    882.22,886.16,890.10,894.04,897.98,901.92,905.86,909.80,913.73,917.67,
    921.60,925.53,929.46,933.39,937.32,941.24,945.17,949.09,953.02,956.94,
    960.86,964.78,968.70,972.61,976.53,980.44,984.36,988.27,992.18,996.09,
    1000.00,1003.91,1007.81,1011.72,1015.62,1019.53,1023.43,1027.33,1031.23,1035.13,
    1039.03,1042.92,1046.82,1050.71,1054.60,1058.50,1062.39,1066.27,1070.16,1074.05,
    1077.94,1081.82,1085.70,1089.59,1093.47,1097.35,1101.23,1105.10,1108.98,1112.86,
    1116.73,1120.60,1124.47,1128.35,1132.22,1136.08,1139.95,1143.82,1147.68,1151.55,
    1155.41,1159.27,1163.13,1166.99,1170.85,1174.70,1178.56,1182.41,1186.27,1190.12,
    1193.97,1197.82,1201.67,1205.52,1209.36,1213.21,1217.05,1220.90,1224.74,1228.58,
    1232.42,1236.26,1240.10,1243.93,1247.77,1251.60,1255.43,1259.26,1263.09,1266.92,
    1270.75,1274.58,1278.40,1282.23,1286.05,1289.87,1293.70,1297.52,1301.33,1305.15,
    1308.97,1312.78,1316.60,1320.41,1324.22,1328.03,1331.84,1335.65,1339.46,1343.26,
    1347.07,1350.87,1354.68,1358.48,1362.28,1366.08,1369.88,1373.67,1377.47,1381.26,
    1385.06,1388.85,1392.64,1396.43,1400.22,1404.01,1407.79,1411.58,1415.36,1419.14,
    1422.93,1426.71,1430.49,1434.26,1438.04,1441.82,1445.59,1449.37,1453.14,1456.91,
    1460.68,1464.45,1468.22,1471.98,1475.75,1479.51,1483.28,1487.04,1490.80,1494.56,
    1498.32,1502.08,1505.83,1509.59,1513.34,1517.10,1520.85,1524.60,1528.35,1532.10,
    1535.84,1539.59,1543.33,1547.08,1550.82,1554.56,1558.30,1562.04,1565.78,1569.52,
    1573.25,1576.99,1580.72,1584.45,1588.18,1591.91,1595.64,1599.37,1603.10,1606.82,
    1610.54,1614.27,1617.99,1621.71,1625.43,1629.15,1632.86,1636.58,1640.30,1644.01,
    1647.72,1651.43,1655.14,1658.85,1662.56,1666.27,1669.97,1673.68,1677.38,1681.08
};

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int open_adc(hgobj gobj);
PRIVATE void close_adc(hgobj gobj);
PRIVATE int read_voltage(hgobj gobj, double *voltage);
PRIVATE BOOL ohms_to_celsius(double ohms, double *celsius);
PRIVATE void read_probe(hgobj gobj);
PRIVATE int send_reading_to_gate(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_last_reading(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATACM (DTP_SCHEMA,    "last-reading",     0,                  0,              cmd_last_reading,"The last reading of the probe"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_STRING,  "url_gate",         SDF_PERSIST,        "",         "Url of the gate that receives the readings, restart needed"),
SDATA (DTP_STRING,  "jwt",              SDF_PERSIST|SDF_SECRET, "",     "Token for the gate, sent in the header Authorization, only by https. Empty: no header"),
SDATA (DTP_STRING,  "cert_pem",         SDF_PERSIST,        "",         "Certificate of the CA of the gate, PEM format. Without it a https gate is refused"),
SDATA (DTP_INTEGER, "timeout_reading",  SDF_PERSIST,        "10",       "Seconds between readings"),
SDATA (DTP_REAL,    "divider_ohms",     SDF_PERSIST,        "4610",     "Resistor of the voltage divider, in ohms"),
SDATA (DTP_INTEGER, "i2c_port",         SDF_PERSIST,        "0",        "I2C port of the ADC"),
SDATA (DTP_INTEGER, "i2c_sda",          SDF_PERSIST,        "32",       "GPIO of the SDA of the ADC"),
SDATA (DTP_INTEGER, "i2c_scl",          SDF_PERSIST,        "13",       "GPIO of the SCL of the ADC"),
SDATA (DTP_INTEGER, "txMsgs",           SDF_RSTATS,         "0",        "Readings sent"),
SDATA (DTP_INTEGER, "rxMsgs",           SDF_RSTATS,         "0",        "Answers received"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
    TRACE_READINGS = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace the messages with the gate"},
{"readings",        "Trace the readings of the probe"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj gobj_http_cli;
    hgobj gobj_controlcenter;
    json_int_t timeout_reading;
    double divider_ohms;

    uint64_t t_reading;
    json_t *jn_last_reading;

    i2c_dev_t adc;
    BOOL adc_open;
    BOOL adc_failed;    // said already, until it works

    json_int_t txMsgs;
    json_int_t rxMsgs;
} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The tick of the yuno, one each second. It arrives in every state.
     */
    gobj_subscribe_event(gobj_yuno(), EV_TIMEOUT_PERIODIC, NULL, gobj);

    const char *url_gate = gobj_read_str_attr(gobj, "url_gate");
    if(empty_string(url_gate)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "No url_gate: the probe is not read",
            NULL
        );
    } else if(!empty_string(gobj_read_str_attr(gobj, "jwt")) && strncmp(url_gate, "https:", 6)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The token is not sent in clear: with a jwt, url_gate must be https",
            "url_gate",     "%s", url_gate,
            NULL
        );
    } else {
        json_t *kw = json_pack("{s:s, s:s}",
            "url", url_gate,
            "cert_pem", gobj_read_str_attr(gobj, "cert_pem")
        );
        priv->gobj_http_cli = gobj_create_pure_child("gate", C_PROT_HTTP_CL, kw, gobj);
        gobj_set_bottom_gobj(gobj, priv->gobj_http_cli);
    }

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(timeout_reading,       gobj_read_integer_attr)
    SET_PRIV(divider_ohms,          gobj_read_real_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(timeout_reading,     gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(divider_ohms,      gobj_read_real_attr)
    ELIF_EQ_SET_PRIV(txMsgs,            gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(rxMsgs,            gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method reading
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    if(strcmp(name, "txMsgs")==0) {
        v.found = 1;
        v.v.i = priv->txMsgs;
    } else if(strcmp(name, "rxMsgs")==0) {
        v.found = 1;
        v.v.i = priv->rxMsgs;
    }
    return v;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_last_reading)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method play
 *      The yuno has network and time: the sockets can be opened
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_http_cli) {
        gobj_start(priv->gobj_http_cli);
    }

    priv->gobj_controlcenter = gobj_find_service("controlcenter_c", FALSE);
    if(priv->gobj_controlcenter) {
        gobj_start(priv->gobj_controlcenter);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 *      The network is lost: the sockets must be closed
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_http_cli) {
        gobj_stop(priv->gobj_http_cli);
    }
    if(priv->gobj_controlcenter) {
        gobj_stop(priv->gobj_controlcenter);
    }

    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_last_reading(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->jn_last_reading) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: no reading yet", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        json_incref(priv->jn_last_reading),
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A step with the ADC failed. Said once, until the ADC works again.
 ***************************************************************************/
PRIVATE int adc_step_failed(hgobj gobj, const char *step, esp_err_t err)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->adc_failed) {
        priv->adc_failed = TRUE;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The ADC of the probe does not work",
            "step",         "%s", step,
            "esp_error",    "%s", esp_err_to_name(err),
            "i2c_port",     "%d", (int)gobj_read_integer_attr(gobj, "i2c_port"),
            "i2c_sda",      "%d", (int)gobj_read_integer_attr(gobj, "i2c_sda"),
            "i2c_scl",      "%d", (int)gobj_read_integer_attr(gobj, "i2c_scl"),
            NULL
        );
    }
    close_adc(gobj);
    return -1;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int open_adc(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    esp_err_t err;

    if(priv->adc_open) {
        return 0;
    }

    if((err = i2cdev_init()) != ESP_OK) {
        return adc_step_failed(gobj, "i2cdev_init", err);
    }
    if((err = ads111x_init_desc(
        &priv->adc,
        ADS111X_ADDR_GND,
        (int)gobj_read_integer_attr(gobj, "i2c_port"),
        (int)gobj_read_integer_attr(gobj, "i2c_sda"),
        (int)gobj_read_integer_attr(gobj, "i2c_scl")
    )) != ESP_OK) {
        return adc_step_failed(gobj, "ads111x_init_desc", err);
    }
    priv->adc_open = TRUE;

    if((err = ads111x_set_mode(&priv->adc, ADS111X_MODE_CONTINUOUS)) != ESP_OK) {
        return adc_step_failed(gobj, "ads111x_set_mode", err);
    }
    if((err = ads111x_set_data_rate(&priv->adc, ADS111X_DATA_RATE_8)) != ESP_OK) {
        return adc_step_failed(gobj, "ads111x_set_data_rate", err);
    }
    if((err = ads111x_set_input_mux(&priv->adc, ADS111X_MUX_0_GND)) != ESP_OK) {
        return adc_step_failed(gobj, "ads111x_set_input_mux", err);
    }
    if((err = ads111x_set_gain(&priv->adc, ADC_GAIN)) != ESP_OK) {
        return adc_step_failed(gobj, "ads111x_set_gain", err);
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void close_adc(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->adc_open) {
        priv->adc_open = FALSE;
        ads111x_free_desc(&priv->adc);
        i2cdev_done();
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int read_voltage(hgobj gobj, double *voltage)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(open_adc(gobj) < 0) {
        return -1;  // Error already logged
    }

    int16_t raw = 0;
    esp_err_t err = ads111x_get_value(&priv->adc, &raw);
    if(err != ESP_OK) {
        return adc_step_failed(gobj, "ads111x_get_value", err);
    }
    *voltage = ads111x_gain_values[ADC_GAIN] / ADS111X_MAX_VALUE * (double)raw;

    if(priv->adc_failed) {
        priv->adc_failed = FALSE;
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The ADC of the probe works again",
            NULL
        );
    }
    return 0;
}

/***************************************************************************
 *  Return FALSE if the ohms are out of the table: no probe, or a broken one
 ***************************************************************************/
PRIVATE BOOL ohms_to_celsius(double ohms, double *celsius)
{
    size_t size = ARRAY_SIZE(pt1000_ohms);

    *celsius = 0;
    if(ohms < pt1000_ohms[0] || ohms > pt1000_ohms[size-1]) {
        return FALSE;
    }

    size_t i = 1;
    while(ohms > pt1000_ohms[i]) {
        i++;
    }
    double fraction = (ohms - pt1000_ohms[i-1]) / (pt1000_ohms[i] - pt1000_ohms[i-1]);
    *celsius = PT1000_FIRST_DEGREE + (double)(i-1) + fraction;
    return TRUE;
}

/***************************************************************************
 *  Leave the reading in jn_last_reading, with nulls for what is not known
 ***************************************************************************/
PRIVATE void read_probe(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_last_reading)
    priv->jn_last_reading = json_pack("{s:I, s:n, s:n, s:n}",
        "tm", (json_int_t)time_in_seconds(),
        "temperature",
        "voltage",
        "pt"
    );

    double voltage;
    if(read_voltage(gobj, &voltage) < 0) {
        return; // Error already logged
    }
    json_object_set_new(priv->jn_last_reading, "voltage", json_real(voltage));

    if(voltage < SUPPLY_VOLTAGE) {
        double ohms = voltage * priv->divider_ohms / (SUPPLY_VOLTAGE - voltage);
        json_object_set_new(priv->jn_last_reading, "pt", json_real(ohms));

        double celsius;
        if(ohms_to_celsius(ohms, &celsius)) {
            json_object_set_new(priv->jn_last_reading, "temperature", json_real(celsius));
        }
    }

    if(gobj_trace_level(gobj) & TRACE_READINGS) {
        gobj_trace_json(gobj, priv->jn_last_reading, "🌡 reading");
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send_reading_to_gate(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_msg = json_pack("{s:s, s:s, s:I, s:I, s:s}",
        "id", node_uuid(),
        "event", "trace",
        "t", (json_int_t)time_in_seconds(),
        "free_mem", (json_int_t)esp_get_free_heap_size(),
        "device_type", "esp_sonda"
    );
    json_object_update(jn_msg, priv->jn_last_reading);

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(gobj, jn_msg, "%s ==> %s",
            gobj_short_name(gobj),
            gobj_short_name(priv->gobj_http_cli)
        );
    }

    json_t *jn_headers = json_object();
    const char *jwt = gobj_read_str_attr(gobj, "jwt");
    if(!empty_string(jwt)) {
        json_object_set_new(jn_headers, "Authorization", json_sprintf("Bearer %s", jwt));
    }

    json_t *kw_send = json_pack("{s:s, s:s, s:o, s:o}",
        "method", "POST",
        "resource", "/",
        "headers", jn_headers,
        "data", jn_msg
    );
    if(gobj_send_event(priv->gobj_http_cli, EV_SEND_MESSAGE, kw_send, gobj) < 0) {
        return -1;  // Error already logged
    }
    priv->txMsgs++;
    return 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Connected to the gate
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_reading = start_msectimer(priv->timeout_reading * 1000);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Disconnected from the gate. The connection is tried again by itself.
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    close_adc(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The answer of the gate to a reading
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->rxMsgs++;

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(gobj, kw, "%s <== %s",
            gobj_short_name(gobj),
            gobj_short_name(src)
        );
    }

    json_t *jn_body = kw_get_dict(gobj, kw, "body", 0, 0);
    json_int_t status = jn_body? kw_get_int(gobj, jn_body, "status", -1, 0) : -1;
    if(status != 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "The gate does not take the reading",
            "status",       "%d", (int)status,
            "http_status",  "%d", (int)kw_get_int(gobj, kw, "response_status_code", -1, 0),
            NULL
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The tick of the yuno, with no connection: there is nobody to read for
 ***************************************************************************/
PRIVATE int ac_tick_disconnected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The tick of the yuno, connected
 ***************************************************************************/
PRIVATE int ac_tick_session(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(test_msectimer(priv->t_reading)) {
        priv->t_reading = start_msectimer(priv->timeout_reading * 1000);
        read_probe(gobj);
        send_reading_to_gate(gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
    .mt_writing = mt_writing,
    .mt_reading = mt_reading,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_SONDA);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_disconnected[] = {
        {EV_ON_OPEN,                ac_on_open,              ST_SESSION},
        {EV_TIMEOUT_PERIODIC,       ac_tick_disconnected,    0},
        {0,0,0}
    };
    ev_action_t st_session[] = {
        {EV_TIMEOUT_PERIODIC,       ac_tick_session,         0},
        {EV_ON_MESSAGE,             ac_on_message,           0},
        {EV_ON_CLOSE,               ac_on_close,             ST_DISCONNECTED},
        {0,0,0}
    };

    states_t states[] = {
        {ST_DISCONNECTED,   st_disconnected},
        {ST_SESSION,        st_session},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_ON_MESSAGE,             0},
        {EV_TIMEOUT_PERIODIC,       0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_sonda(void)
{
    return create_gclass(C_SONDA);
}
