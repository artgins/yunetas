#!/usr/bin/env node
/*
 *   The client of test_c_agent_form_save, inside the sandbox of run_test.sh:
 *   it runs the real agent, gives the page form_save.html of gobj-ui to a real
 *   browser, and is the person who types. See README.md.
 *
 *   Usage: client.mjs <work directory>
 *
 *   Copyright (c) 2027, ArtGins.
 *   All Rights Reserved.
 */
import {spawn} from "node:child_process";
import {createServer} from "node:http";
import {existsSync, openSync, readFileSync} from "node:fs";
import {extname, join} from "node:path";
import {createRequire} from "node:module";

const WORK = process.argv[2];
const PAGE_PORT = 8097;
const {chromium} = createRequire(join(WORK, "client.mjs"))("playwright");

let failures = 0;

function check(what, ok, more)
{
    console.log((ok ? "ok    " : "FAIL  ") + what);
    if(!ok) {
        if(more !== undefined) {
            console.log("      " + JSON.stringify(more));
        }
        failures++;
    }
}

const sleep = (ms) => new Promise((resolve) => {
    setTimeout(resolve, ms);
});

/***************************************************************
 *      The agent
 ***************************************************************/
const log = openSync(join(WORK, "agent.log"), "a");

function run_agent()
{
    const child = spawn("./yuneta_agent", ["--config-file=/yuneta/agent/yuneta_agent.json"],
        {cwd: "/yuneta/agent", stdio: ["ignore", log, log]});
    child.ended = new Promise((resolve) => {
        child.on("exit", resolve);
    });
    return child;
}

/***************************************************************
 *      The page
 ***************************************************************/
const TYPES = {".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".svg": "image/svg+xml"};

function give_the_page()
{
    const server = createServer((request, response) => {
        const file = join(WORK, "page", new URL(request.url, "http://x").pathname);
        if(!existsSync(file)) {
            response.writeHead(404).end();
            return;
        }
        response.writeHead(200, {"content-type": TYPES[extname(file)] || "application/octet-stream"});
        response.end(readFileSync(file));
    });
    return new Promise((resolve) => {
        server.listen(PAGE_PORT, "127.0.0.1", () => resolve(server));
    });
}

/***************************************************************
 *      main
 ***************************************************************/
let agent = run_agent();
const server = await give_the_page();
const browser = await chromium.launch({args: ["--no-sandbox"]});
const page = await browser.newPage({viewport: {width: 1280, height: 900}, locale: "en-US"});
const said = [];
page.on("pageerror", (e) => said.push(`pageerror: ${e.message}`));
page.on("console", (m) => {
    if(m.type() === "error") {
        said.push(`console: ${m.text()}`);
    }
});

/***************************************************************
 *      The person
 ***************************************************************/
const ROW = (id) => page.locator(".tabulator-row:visible", {
    has: page.locator(`[tabulator-field=id]`, {hasText: new RegExp(`^${id}$`)})
});
const CELL = (id, field) => ROW(id).locator(`[tabulator-field=${field}]`);
const ROLE = "a-role-of-the-test";     // the ones of the agent are seeds: they do not change
const SAVE = "button.button-save:visible";
const FORM_FIELD = (name) => page.locator(`.yui-form-data-input[name=${name}]:visible`);

async function open_topic(topic)
{
    await page.locator("a:visible", {hasText: new RegExp(`^${topic}$`)}).first().click();
    await page.waitForSelector(".tabulator-row:visible");
    if(await page.locator(".tabulator-row:visible .yi-pen:visible").count() === 0) {
        await page.click("button.button-edit-record:visible");
    }
}

async function open_form(id)
{
    await ROW(id).locator(".yi-pen").first().click();
    await page.waitForSelector(SAVE);
}

async function form_is_closed()
{
    await page.waitForSelector(SAVE, {state: "detached", timeout: 10000});
}

/*  What the toolbar of the form says of its write  */
async function save_button()
{
    return page.$eval(SAVE, (button) => ({
        disabled: button.disabled,
        busy: button.classList.contains("is-loading")
    }));
}

const sent = () => page.evaluate(() => window.qa_sent);

async function open_page()
{
    await page.goto(`http://127.0.0.1:${PAGE_PORT}/form_save.html?url=ws://127.0.0.1:1991&role=yuneta_agent` +
        "&service=agent&treedb=treedb_authzs&user=yuneta");
    await page.waitForSelector("body[data-link=open]", {timeout: 30000});
    await page.locator("a:visible", {hasText: /^roles$/}).first().waitFor();
}

/***************************************************************
 *      1. What a save sends
 ***************************************************************/
async function what_a_save_sends()
{
    await open_topic("users");
    await open_form("yuneta");
    const shown = await page.$$eval(".yui-form-data-input", (inputs) => inputs.map((x) => x.name));
    await FORM_FIELD("max_sessions").fill("7");
    await page.click(SAVE);
    await form_is_closed();
    const writes = await sent();
    const keys = Object.keys(writes[0] ? writes[0].record : {}).sort();
    console.log(`      the form shows: ${shown.join(" ")}`);
    console.log(`      the save sends: ${keys.join(" ")}`);
    check("1. one write goes to the agent", writes.length === 1 && writes[0].command === "update-node", writes);
    check("1. with what was typed, as a number", writes[0].record.id === "yuneta" && writes[0].record.max_sessions === 7,
        writes[0]);
    check("1. and with none of the columns that the form only shows",
        keys.every((key) => ["id", "roles", "disabled", "max_sessions", "credentials", "properties"].includes(key)) &&
        shown.some((name) => name && !keys.includes(name)), {shown, keys});
    await CELL("yuneta", "max_sessions").filter({hasText: /^7$/}).waitFor({timeout: 5000});
    check("1. the table has what the agent says", true);
}

/***************************************************************
 *      2. The link drops in the middle of a save
 ***************************************************************/
async function the_link_drops()
{
    await open_topic("roles");
    await page.click("button.button-new-record:visible");
    await page.waitForSelector(SAVE);
    await FORM_FIELD("id").fill(ROLE);
    await FORM_FIELD("description").fill("before");
    await FORM_FIELD("realm_id").fill("*");
    await FORM_FIELD("service").fill("*");
    await page.click(SAVE);
    await form_is_closed();
    await CELL(ROLE, "description").filter({hasText: /^before$/}).waitFor({timeout: 5000});
    const create = (await sent()).pop();
    check("2. a new record is sent as one that must not exist",
        create.record.id === ROLE && create.options.create_only === true, create);

    await open_form(ROLE);
    await FORM_FIELD("description").fill("typed before the cut");

    agent.kill("SIGSTOP");      // it lives, and it answers nothing
    await page.click(SAVE);
    await sleep(500);
    check("2. with no answer yet, the form is open and busy", (await save_button()).busy, await save_button());
    agent.kill("SIGKILL");
    await agent.ended;
    await page.waitForSelector("body[data-link=closed]");
    await sleep(300);
    const button = await save_button();
    check("2. the link dropped: the form is open, and it is not busy", !button.busy && !button.disabled, button);
    check("2. with what was typed", await FORM_FIELD("description").inputValue() === "typed before the cut");

    agent = run_agent();
    await page.waitForSelector("body[data-link=open]", {timeout: 30000});
    check("2. that write did not arrive", await CELL(ROLE, "description").innerText() === "before");
    await page.click(SAVE);
    await form_is_closed();
    await CELL(ROLE, "description").filter({hasText: /^typed before the cut$/}).waitFor({timeout: 5000});
    check("2. saved again with the link open, the agent has it", true);
}

/***************************************************************
 *      3. And it is in the disk
 ***************************************************************/
async function after_a_restart()
{
    agent.kill("SIGINT");
    await agent.ended;
    agent = run_agent();
    await open_page();
    await open_topic("roles");
    check("3. after a restart of the agent",
        await CELL(ROLE, "description").innerText() === "typed before the cut");
}

try {
    await open_page();
    await what_a_save_sends();
    await the_link_drops();
    await after_a_restart();
} catch(e) {
    check(`the test ends: ${e.stack}`, false);
    if(process.env.SHOT) {
        await page.screenshot({path: process.env.SHOT});
    }
}

/*  A refused connection is of the browser, and the agent was not there  */
const errors = said.filter((text) => !/WebSocket connection to/.test(text));
check("the console of the browser has no error", errors.length === 0, errors.slice(0, 10));
await browser.close();
server.close();
agent.kill("SIGINT");
await agent.ended;
process.exit(failures ? 1 : 0);
