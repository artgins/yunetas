#!/usr/bin/env node
/*
 *   The client of test_c_encryption_whole_path: the end user, whose private
 *   text is encrypted here with e2e.js of gobj-js, and the operator, who
 *   makes, rotates, exports and imports the keys of the store with the
 *   commands of the agent. See README.md.
 *
 *   Usage: client.mjs <step> <directory shared by the two nodes> <gobj-js>
 *   Steps, in order: public (node 2), keys and write (node 1),
 *   nokeys, import and read (node 2).
 *
 *   Copyright (c) 2026, ArtGins.
 *   All Rights Reserved.
 */
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [STEP, SHARED, GOBJ_JS] = process.argv.slice(2);

const {
    e2e_is_value,
    e2e_create_key,
    e2e_open_key,
    e2e_encrypt,
    e2e_decrypt,
} = await import(pathToFileURL(join(GOBJ_JS, "src", "e2e.js")).href);

const AGENT = {url: "ws://127.0.0.1:1991", role: "yuneta_agent", service: "agent", i_am: "ycommand"};
const NOTES = {url: "ws://127.0.0.1:7730", role: "notes", service: "notes", i_am: "browser"};
const KEYS_FILE = "/yuneta/agent/keys/notes.keys";
const TREEDB = "treedb_notes";

const PASSPHRASE = "correct horse battery staple";
const OTHER_PASSPHRASE = "another passphrase of another user";
const TEXTS = {
    n1: "PRIVATE-TEXT-ONE: the alarm code is 4711, ñandú €",
    n2: "PRIVATE-TEXT-TWO: written after the rotation",
};
const CHANGED = "PRIVATE-TEXT-ONE-CHANGED: the alarm code is 1174";
const TITLES = {n1: "OPEN-TITLE-ONE", n2: "OPEN-TITLE-TWO"};

let failures = 0;
let last_comment = "";      // of the last answer: it says why a check failed

function check(what, ok)
{
    console.log((ok ? "ok    " : "FAIL  ") + what);
    if(!ok) {
        console.log(`      the last answer: ${last_comment}`);
        failures++;
    }
}

/*
 *  A session with a yuno, with the frames that C_IEVENT_CLI of gobj-js
 *  writes. The yuno may be starting: up to 30 s
 */
function open_socket(url)
{
    return new Promise((resolve) => {
        const ws = new WebSocket(url);
        ws.binaryType = "arraybuffer";
        ws.onopen = () => {
            ws.onerror = null;
            resolve(ws);
        };
        ws.onerror = () => {
            resolve(null);
        };
    });
}

function routing(yuno)
{
    return {
        dst_yuno: "", dst_role: yuno.role, dst_service: yuno.service,
        src_yuno: "", src_role: yuno.i_am, src_service: "cli",
        user: "yuneta", host: "sandbox",
    };
}

function next_event(ws, names)
{
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
            reject(new Error("no answer in 20 s: " + names.join(", ")));
        }, 20000);
        ws.onclose = () => {
            clearTimeout(timer);
            reject(new Error("the yuno closed the session"));
        };
        ws.onmessage = (ev) => {
            const text = typeof ev.data === "string"
                ? ev.data
                : new TextDecoder().decode(ev.data);
            const iev = JSON.parse(text);
            if(names.includes(iev.event)) {
                clearTimeout(timer);
                resolve(iev.kw);
            }
        };
    });
}

async function connect(yuno)
{
    let ws = null;
    for(let i = 0; i < 300 && !ws; i++) {
        ws = await open_socket(yuno.url);
        if(!ws) {
            await new Promise((resolve) => {
                setTimeout(resolve, 100);
            });
        }
    }
    if(!ws) {
        throw new Error("nobody listens on " + yuno.url);
    }
    const ack = next_event(ws, ["EV_IDENTITY_CARD_ACK"]);
    ws.send(JSON.stringify({
        event: "EV_IDENTITY_CARD",
        kw: {
            yuno_role: yuno.i_am, yuno_id: "", yuno_name: "x", yuno_tag: "",
            yuno_version: "1", yuno_release: "1", yuneta_version: "",
            playing: false, pid: process.pid, watcher_pid: 0,
            jwt: "", username: "yuneta", launch_id: 0, yuno_startdate: "",
            id: "sandbox", realm_id: "", required_services: [],
            __md_iev__: {
                ievent_gate_stack: [routing(yuno)],
                __msg_type__: "__identity__",
            },
        },
    }));
    const kw = await ack;
    if(kw.result !== 0) {
        throw new Error("the session is refused: " + kw.comment);
    }
    return {ws, yuno};
}

async function ask(session, command, kw_cmd = {})
{
    const answer = next_event(session.ws, ["EV_MT_COMMAND_ANSWER"]);
    session.ws.send(JSON.stringify({
        event: "EV_MT_COMMAND",
        kw: {
            __command__: command,
            ...kw_cmd,
            __md_iev__: {
                ievent_gate_stack: [routing(session.yuno)],
                __msg_type__: "__command__",
                command_stack: [{command: command, kw: {}}],
            },
        },
    }));
    const kw = await answer;
    last_comment = `${command}: ${kw.result}, ${kw.comment}`;
    return kw;
}

function treedb(session, command, topic_name, kw_cmd)
{
    return ask(session, command, {service: TREEDB, topic_name, ...kw_cmd});
}

function close(session)
{
    session.ws.onclose = null;
    session.ws.close();
}

const shared = (name) => {
    return join(SHARED, name);
};
const read_json = (path) => {
    return JSON.parse(readFileSync(path, "utf8"));
};
const context_of = (id) => {
    return `notes^${id}^secret`;
};

/*
 *  Node 2: its public key, that its operator gives to the one of node 1
 */
async function step_public()
{
    const agent = await connect(AGENT);
    const r = await ask(agent, "node-wrap-key");
    if((r.comment || "").includes("needs OpenSSL")) {
        console.log("SKIPPED: " + r.comment);
        process.exit(77);
    }
    check("node 2: node-wrap-key", r.result === 0 && r.data && r.data.fingerprint);
    writeFileSync(shared("public.json"), JSON.stringify(r.data));
    close(agent);
}

/*
 *  Node 1: the keys of the store
 */
async function step_keys()
{
    const agent = await connect(AGENT);
    const r = await ask(agent, "create-store-key", {name: "notes"});
    check("node 1: create-store-key", r.result === 0 && r.data.path === KEYS_FILE);
    close(agent);
}

/*
 *  Node 1: the user writes from a browser, the operator rotates the key of
 *  the store, and exports the keys for node 2
 */
async function step_write()
{
    const notes = await connect(NOTES);
    const {key, descriptor} = await e2e_create_key(PASSPHRASE);

    let r = await treedb(notes, "create-node", "users",
        {record: {id: "ana", e2e_key: descriptor}});
    check("the user is created with the descriptor of their key", r.result === 0);

    r = await treedb(notes, "create-node", "notes",
        {record: {id: "n0", title: "x", secret: TEXTS.n1}});
    check("a private text that is not encrypted: refused", r.result < 0);
    r = await treedb(notes, "node", "notes", {node_id: "n0"});
    check("and nothing of it is in the treedb", !(r.data && r.data.id));

    const value1 = await e2e_encrypt(key, TEXTS.n1, context_of("n1"));
    r = await treedb(notes, "create-node", "notes",
        {record: {id: "n1", title: TITLES.n1, secret: value1}});
    check("a note with its private text encrypted here: created",
        r.result === 0 && r.data.secret === value1);

    /*
     *  Another device of the user has only the passphrase
     */
    const device2 = await connect(NOTES);
    r = await treedb(device2, "node", "users", {node_id: "ana"});
    const key2 = await e2e_open_key(r.data.e2e_key, PASSPHRASE);
    r = await treedb(device2, "node", "notes", {node_id: "n1"});
    check("a second device reads the text with the passphrase alone",
        r.data.title === TITLES.n1 && e2e_is_value(r.data.secret) &&
        await e2e_decrypt(key2, r.data.secret, context_of("n1")) === TEXTS.n1);

    r = await treedb(device2, "update-node", "notes",
        {record: {id: "n1", secret: await e2e_encrypt(key2, CHANGED, context_of("n1"))}});
    check("the second device changes the text", r.result === 0);
    close(device2);
    r = await treedb(notes, "node", "notes", {node_id: "n1"});
    check("the first device reads the change",
        await e2e_decrypt(key, r.data.secret, context_of("n1")) === CHANGED);

    /*
     *  The operator rotates the key of the store: the first note keeps the
     *  version 1, the second one is written with the 2
     */
    const agent = await connect(AGENT);
    r = await ask(agent, "rotate-store-key", {name: "notes"});
    check("node 1: rotate-store-key", r.result === 0 && r.data.current === 2);
    r = await ask(notes, "reload-keys", {service: "treedbs"});
    check("the yuno reads its file of keys again", r.result === 0);
    r = await treedb(notes, "create-node", "notes", {record: {
        id: "n2", title: TITLES.n2,
        secret: await e2e_encrypt(key, TEXTS.n2, context_of("n2")),
    }});
    check("a note written with the new key of the store", r.result === 0);
    close(notes);

    /*
     *  The keys go to node 2 wrapped for its public key
     */
    const recipient = read_json(shared("public.json"));
    r = await ask(agent, "export-store-key",
        {name: "notes", recipient, fingerprint: recipient.fingerprint});
    check("node 1: export-store-key for node 2", r.result === 0 && r.data.wrap === 1);
    writeFileSync(shared("wrapped.json"), JSON.stringify(r.data));
    close(agent);

    /*
     *  What run_test.sh looks for where it must not be
     */
    const keys = read_json(KEYS_FILE).keys;
    check("the file of keys has the two versions", Object.keys(keys).join() === "1,2");
    writeFileSync(shared("store_keys.txt"), Object.values(keys).join("\n") + "\n");
    writeFileSync(shared("private.txt"),
        [...Object.values(TEXTS), CHANGED, PASSPHRASE].join("\n") + "\n");
    writeFileSync(shared("titles.txt"), Object.values(TITLES).join("\n") + "\n");
}

/*
 *  Node 2 has the store of node 1 and not its keys
 */
async function step_nokeys()
{
    const notes = await connect(NOTES);
    const r = await treedb(notes, "nodes", "notes", {});
    check("the replica with no keys answers no note",
        !Array.isArray(r.data) || r.data.length === 0);
    check("and nothing of a note is in its answer",
        !JSON.stringify(r).includes("OPEN-TITLE"));
    close(notes);
}

/*
 *  Node 2: its operator imports the keys
 */
async function step_import()
{
    const agent = await connect(AGENT);
    const r = await ask(agent, "import-store-key",
        {name: "notes", wrapped: read_json(shared("wrapped.json"))});
    check("node 2: import-store-key, the two versions",
        r.result === 0 && r.data.versions.join() === "1,2");
    close(agent);
}

/*
 *  Node 2: the user reads from the replica
 */
async function step_read()
{
    const notes = await connect(NOTES);
    let r = await ask(notes, "treedb-info", {service: TREEDB});
    check("the treedb of node 2 is a replica", r.data && r.data.master === false);

    r = await treedb(notes, "nodes", "notes", {});
    check("the replica reads the notes of the two keys of the store",
        r.result === 0 && r.data.map((note) => note.id).sort().join() === "n1,n2");
    const secrets = {};
    for(const note of r.data || []) {
        secrets[note.id] = note.secret;
        check(`the title of ${note.id}`, note.title === TITLES[note.id]);
        check(`the text of ${note.id} is still encrypted for the replica`,
            e2e_is_value(note.secret));
    }

    r = await treedb(notes, "node", "users", {node_id: "ana"});
    const descriptor = r.data.e2e_key;
    const key = await e2e_open_key(descriptor, PASSPHRASE);
    check("the user reads the first text, as it was changed",
        await e2e_decrypt(key, secrets.n1, context_of("n1")) === CHANGED);
    check("the user reads the second text",
        await e2e_decrypt(key, secrets.n2, context_of("n2")) === TEXTS.n2);

    let refused = false;
    try {
        await e2e_open_key(descriptor, OTHER_PASSPHRASE);
    } catch(e) {
        refused = true;
    }
    check("another passphrase does not open the key", refused);
    refused = false;
    try {
        await e2e_decrypt(key, secrets.n1, context_of("n2"));
    } catch(e) {
        refused = true;
    }
    check("the text of a note put in another note does not decrypt", refused);

    r = await treedb(notes, "create-node", "notes", {record: {id: "n3", title: "x"}});
    check("a write in the replica: refused", r.result < 0);
    close(notes);
}

const STEPS = {
    public: step_public,
    keys: step_keys,
    write: step_write,
    nokeys: step_nokeys,
    import: step_import,
    read: step_read,
};

try {
    await STEPS[STEP]();
} catch(e) {
    check(`the step '${STEP}' ends: ${e.stack}`, false);
}
if(failures) {
    console.log(`${failures} checks failed in the step '${STEP}'`);
}
process.exit(failures ? 1 : 0);
