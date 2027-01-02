#!/usr/bin/env node
/*
 *   The client of test_c_doccenter: it makes a git repository, runs the real
 *   agent and the real doccenter, and is the users that read. See README.md.
 *
 *   Usage: client.mjs <work directory>
 *
 *   Copyright (c) 2027, ArtGins.
 *   All Rights Reserved.
 */
import { execFileSync, spawn } from "node:child_process";
import {
    copyFileSync, existsSync, mkdirSync, openSync, readdirSync, readFileSync,
    renameSync, rmSync, statSync, symlinkSync, utimesSync, writeFileSync,
} from "node:fs";
import { dirname, join } from "node:path";

const WORK = process.argv[2];
const AGENT = {url: "ws://127.0.0.1:1991", role: "yuneta_agent", service: "agent", i_am: "ycommand"};
const DOCS = {url: "ws://127.0.0.1:1640", role: "doccenter", service: "doccenter", i_am: "browser"};
const KEYS_FILE = "/yuneta/agent/keys/doccenter.keys";
const REPO = "/yuneta/repos/team.git";
const TREE = "/dev/shm/tree";       // the repository of who writes: not of the yuno
const PASSWORD = "a-password-of-the-test";

/*
 *  Every document has this word, and so have their names: see clear_text()
 */
const MARK = "ZEBRA";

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

function sleep(ms)
{
    return new Promise((resolve) => {
        setTimeout(resolve, ms);
    });
}

/***************************************************************
 *      The repository
 ***************************************************************/
const FIRST_DATE = "2026-12-01T10:00:00Z";
const SECOND_DATE = "2026-12-02T11:00:00Z";
const epoch = (date) => Date.parse(date) / 1000;
let commit_date = "";       // of the next commits, "" for now

function git(...args)
{
    return execFileSync("git", ["-C", TREE, "-c", "user.name=x", "-c", "user.email=x@x", ...args], {
        env: {
            PATH: process.env.PATH, GIT_CONFIG_NOSYSTEM: "1", GIT_CONFIG_GLOBAL: "/dev/null", HOME: "/",
            ...(commit_date ? {GIT_COMMITTER_DATE: commit_date} : {})
        },
        encoding: "utf8",
        stdio: ["ignore", "pipe", "ignore"],
    }).trim();
}

function write(path, content)
{
    const full = join(TREE, path);
    mkdirSync(dirname(full), {recursive: true});
    writeFileSync(full, content);
}

function push(message)
{
    git("add", "-A");
    git("commit", "-q", "-m", message);
    git("push", "-q", REPO, "HEAD:main");
    return git("rev-parse", "HEAD");
}

/*
 *  Push a tree with each document of `repeated` twice: git does not make it,
 *  and it does not refuse it
 */
function push_repeated(repeated)
{
    const options = {
        env: {PATH: process.env.PATH, GIT_CONFIG_NOSYSTEM: "1", GIT_CONFIG_GLOBAL: "/dev/null", HOME: "/"},
        stdio: ["pipe", "pipe", "ignore"],
    };
    const tree = execFileSync("git", ["-C", TREE, "hash-object", "-t", "tree", "-w", "--literally", "--stdin"], {
        ...options,
        input: Buffer.concat([
            execFileSync("git", ["-C", TREE, "cat-file", "tree", "HEAD^{tree}"], options),
            ...repeated.flatMap((name) => {
                return [Buffer.from(`100644 ${name}\0`), Buffer.from(git("rev-parse", `HEAD:${name}`), "hex")];
            }),
        ]),
    }).toString().trim();
    const commit = git("commit-tree", "-p", "HEAD", "-m", "by hand", tree);
    git("push", "-q", REPO, `+${commit}:main`);
    return commit;
}

const DEV = `# State of dev\n\nDoing the ${MARK} one.\n\n## Waiting\n\nNothing.\n`;

function make_sources()
{
    execFileSync("git", ["init", "-q", "--bare", "-b", "main", REPO]);
    execFileSync("git", ["-C", REPO, "config", "uploadpack.allowFilter", "true"]);
    mkdirSync(TREE);
    git("init", "-q", "-b", "main");
    write("README.md", `# ${MARK} repository\n\nThe first page.\n`);
    write(`states/${MARK}-dev.md`, DEV);
    write("states/travel.md", `No title here, ${MARK}.\n`);
    write("states/README.md", "# How a state is written\n");
    write("requests/one.md", "```\n# not a title\n```\n\n# The `one` request #\n\nDo it.\n");
    write("with space and ñ.md", `# ${MARK} Ñandú\n`);
    write("back`tick.md", `# ${MARK} tick\n`);
    write("image.png", `${MARK} png`);
    write(".github/hidden.md", `# ${MARK} hidden\n`);
    write("excluded/one.md", `# ${MARK} excluded\n`);
    write(`${MARK}-big.md`, `# ${MARK} big\n` + "x".repeat(100000));
    write(`${MARK}-binary.md`, Buffer.from(`# ${MARK}\0binary`));
    writeFileSync(Buffer.from(`${TREE}/caf\xe9.md`, "latin1"), `# ${MARK} with a name that is not UTF-8\n`);
    symlinkSync("/etc/passwd", join(TREE, "link.md"));

    mkdirSync("/yuneta/manual/part", {recursive: true});
    writeFileSync("/yuneta/manual/start.md", "# Start here\n\nManual.\n");
    utimesSync("/yuneta/manual/start.md", epoch(SECOND_DATE), epoch(SECOND_DATE));
    writeFileSync("/yuneta/manual/part/two.txt", "Two\n");
    writeFileSync(Buffer.from("/yuneta/manual/caf\xe9.md", "latin1"), "# Not UTF-8\n");
    symlinkSync("/etc/passwd", "/yuneta/manual/link.md");
    commit_date = FIRST_DATE;
    return push("first");
}

/***************************************************************
 *      The programs
 ***************************************************************/
function run(name, log, ...configs)
{
    const fd = openSync(join(WORK, log), "a");
    const files = configs.map((config) => {
        return join(WORK, config);
    });
    const child = spawn(join(WORK, name), ["--config-file=" + (
        files.length === 1 ? files[0] : JSON.stringify(files)
    )], {
        stdio: ["ignore", fd, fd],
    });
    child.ended = new Promise((resolve) => {
        child.on("exit", (code, signal) => {
            resolve(signal || code);
        });
    });
    return child;
}

async function stop(name, child)
{
    child.kill("SIGINT");
    const how = await Promise.race([child.ended, sleep(15000)]);
    if(how === undefined) {
        child.kill("SIGKILL");
    }
    check(`${name} ends in order`, how === 0);
}

/***************************************************************
 *      A session with a yuno, as C_IEVENT_CLI of gobj-js writes it
 ***************************************************************/
function routing(yuno, service)
{
    return {
        dst_yuno: "", dst_role: yuno.role, dst_service: service || yuno.service,
        src_yuno: "", src_role: yuno.i_am, src_service: "cli",
        user: "x", host: "sandbox",
    };
}

function open_socket(url)
{
    return new Promise((resolve) => {
        const ws = new WebSocket(url);
        ws.binaryType = "arraybuffer";
        ws.onopen = () => {
            resolve(ws);
        };
        ws.onerror = () => {
            resolve(null);
        };
    });
}

async function connect(yuno, username, password)
{
    let ws = null;
    for(let i = 0; i < 100 && !ws; i++) {
        ws = await open_socket(yuno.url);
        if(!ws) {
            await sleep(100);
        }
    }
    if(!ws) {
        throw new Error("nobody listens on " + yuno.url);
    }
    const session = {ws, yuno, events: [], closed: false};
    ws.onclose = () => {
        session.closed = true;
    };
    ws.onmessage = (ev) => {
        const text = typeof ev.data === "string" ? ev.data : new TextDecoder().decode(ev.data);
        session.events.push(JSON.parse(text));
    };
    ws.send(JSON.stringify({
        event: "EV_IDENTITY_CARD",
        kw: {
            yuno_role: yuno.i_am, yuno_id: "", yuno_name: "x", yuno_tag: "",
            yuno_version: "1", yuno_release: "1", yuneta_version: "",
            playing: false, pid: process.pid, watcher_pid: 0,
            jwt: "", username, password: password || "", launch_id: 0, yuno_startdate: "",
            id: "sandbox", realm_id: "", required_services: [],
            __md_iev__: {
                ievent_gate_stack: [routing(yuno)],
                __msg_type__: "__identity__",
            },
        },
    }));
    const kw = await next_event(session, "EV_IDENTITY_CARD_ACK");
    last_comment = `identity card of ${username}: ${kw.result}, ${kw.comment}`;
    if(kw.result !== 0) {
        ws.close();
        return null;
    }
    return session;
}

async function next_event(session, name, seconds = 20)
{
    for(let i = 0; i < seconds * 50; i++) {
        const at = session.events.findIndex((iev) => {
            return iev.event === name;
        });
        if(at >= 0) {
            return session.events.splice(at, 1)[0].kw;
        }
        if(session.closed) {
            throw new Error(`the yuno closed the session, waiting for ${name}`);
        }
        await sleep(20);
    }
    throw new Error(`no ${name} in ${seconds} s`);
}

async function ask(session, command, kw_cmd = {}, service = "")
{
    session.ws.send(JSON.stringify({
        event: "EV_MT_COMMAND",
        kw: {
            __command__: command,
            ...(service ? {service} : {}),
            ...kw_cmd,
            __md_iev__: {
                ievent_gate_stack: [routing(session.yuno)],
                __msg_type__: "__command__",
                command_stack: [{command: command, kw: {}}],
            },
        },
    }));
    const kw = await next_event(session, "EV_MT_COMMAND_ANSWER");
    last_comment = `${command}: ${kw.result}, ${kw.comment}`;
    return kw;
}

function subscribe(session, event, service = "")
{
    session.ws.send(JSON.stringify({
        event,
        kw: {
            __md_iev__: {
                ievent_gate_stack: [routing(session.yuno, service)],
                __msg_type__: "__subscribing__",
            },
        },
    }));
}

/*
 *  Ask for a read, and wait for its end. The yuno takes one each second.
 */
async function refresh(session, source)
{
    await sleep(1100);
    session.events = session.events.filter((iev) => {
        return iev.event !== "EV_SOURCE_UPDATED";
    });
    const r = await ask(session, "refresh-source", {source});
    if(r.result !== 0) {
        throw new Error(r.comment);
    }
    return await next_event(session, "EV_SOURCE_UPDATED", 30);
}

const paths_of = (list) => {
    return (list || []).map((document) => {
        return document.path;
    }).sort();
};
const same = (a, b) => {
    return JSON.stringify(a) === JSON.stringify(b);
};

/***************************************************************
 *      Where nothing in clear must be
 ***************************************************************/
function files_of(directory)
{
    return readdirSync(directory, {withFileTypes: true, recursive: true}).filter((entry) => {
        return entry.isFile();
    }).map((entry) => {
        return join(entry.parentPath, entry.name);
    });
}

function clear_text(what, files, words)
{
    const found = files.filter((file) => {
        const bytes = readFileSync(file);
        return words.some((word) => {
            return file.includes(word) || bytes.includes(word);
        });
    });
    check(`${what}: nothing in clear in its ${files.length} files`, files.length > 0 && found.length === 0);
    for(const file of found) {
        console.log("      " + file);
    }
}

/***************************************************************
 *      The steps
 ***************************************************************/
async function without_keys()
{
    const doccenter = run("doccenter", "nokeys.log", "doccenter.json");
    const how = await Promise.race([doccenter.ended, sleep(15000)]);
    check("with no file of keys, the yuno ends by itself", how === 0);
    if(how === undefined) {
        doccenter.kill("SIGKILL");
    }
    check("and its log says that the keys do not load",
        readFileSync(join(WORK, "nokeys.log"), "utf8").includes("keys"));
    check("and it kept no document", !files_of("/yuneta/store").some((file) => {
        return file.includes("documents/keys");
    }));
}

async function make_keys()
{
    const agent = run("yuneta_agent", "agent.log", "agent.json");
    const session = await connect(AGENT, "yuneta");
    const r = await ask(session, "create-store-key", {name: "doccenter"});
    check("the agent makes the keys in the path of the default configuration",
        r.result === 0 && r.data.path === KEYS_FILE && existsSync(KEYS_FILE));
    session.ws.close();
    await stop("the agent", agent);
}

/*
 *  What the store has is given before the first read, which here fails
 */
async function with_another_configuration()
{
    const config = JSON.parse(readFileSync(join(WORK, "doccenter.json"), "utf8"));
    const team = config.global["doccenter.sources"][0];
    async function list_of_team(what)
    {
        writeFileSync(join(WORK, "other.json"), JSON.stringify(config));
        const doccenter = run("doccenter", "other.log", "other.json");
        const ana = await user("ana");
        let row = {};
        for(let i = 0; i < 300 && !row.result; i++) {
            await sleep(50);
            row = (await ask(ana, "list-sources")).data[0];
        }
        check(`${what}: its read fails`, row.result === "fetch-failed");
        const list = (await ask(ana, "list-documents", {source: "team"})).data;
        await stop("doccenter", doccenter);
        return paths_of(list.documents);
    }

    renameSync(REPO, REPO + ".away");
    team.exclude.push("new.md");
    let paths = await list_of_team("one more pattern in exclude");
    check("and the document that it excludes is not given",
        paths.length === TEAM.length - 1 && !paths.includes("new.md"));
    team.url = "file:///yuneta/repos/another.git";
    paths = await list_of_team("the same id with another repository");
    check("and no document of the last repository is given", same(paths, []));
    renameSync(REPO + ".away", REPO);
}

/*
 *  The file of keys is an older one than the store
 */
async function with_an_old_copy_of_the_keys()
{
    copyFileSync(KEYS_FILE, KEYS_FILE + ".old");
    const agent = run("yuneta_agent", "agent.log", "agent.json");
    const session = await connect(AGENT, "yuneta");
    const r = await ask(session, "rotate-store-key", {name: "doccenter"});
    check("the agent makes a second version of the key", r.result === 0);
    session.ws.close();
    await stop("the agent", agent);

    const doccenter = run("doccenter", "rotated.log", "doccenter.json");
    const ana = await user("ana");
    await first_read_is_done(ana, "team");
    write("new.md", `# New ${MARK}, with the second key\n`);
    push("fourth");
    await refresh_by_list(ana, "team");
    await stop("doccenter", doccenter);

    copyFileSync(KEYS_FILE + ".old", KEYS_FILE);
    for(const config of ["old_keys.json", "no_keys.json"]) {
        const closed = run("doccenter", "old_keys.log", "doccenter.json", config);
        const how = await Promise.race([closed.ended, sleep(15000)]);
        check(`with ${config}, the yuno ends by itself`, how === 0);
        if(how === undefined) {
            closed.kill("SIGKILL");
        }
    }
    const log = readFileSync(join(WORK, "old_keys.log"), "utf8");
    check("with the old copy, it says that the keys do not read all of the store",
        log.includes("The store of the documents is encrypted, and its keys do not read all of it"));
    check("with no keys, that the store is encrypted",
        log.includes("The store is encrypted and this yuno has no keys_file"));
}

async function make_users(root)
{
    for(const [name, role] of [["ana", "team"], ["bob", "manual"], ["eve", "nothing"]]) {
        const r = await ask(root, "create-user", {
            username: name + "@example.com", role: `roles^reader-${role}^users`,
            password: PASSWORD, hashIterations: 1000,
        }, "authz");
        check(`the user ${name}, with the role reader-${role}`, r.result === 0);
    }
}

const TEAM = [
    "README.md", "back`tick.md", "requests/one.md", "states/README.md",
    `states/${MARK}-dev.md`, "states/travel.md", "with space and ñ.md",
].sort();

async function who_reads_what(root, ana, bob, eve, commit)
{
    let r = await ask(root, "list-sources");
    check("root sees the two sources that are well written",
        same(r.data.map((s) => s.source), ["team", "manual"]));

    r = await ask(ana, "list-sources");
    check("ana sees hers alone", r.result === 0 && same(r.data.map((s) => s.source), ["team"]));
    check("with its title, its commit and its count",
        r.data[0].title === "The team" && r.data[0].commit === commit &&
        r.data[0].documents === TEAM.length && r.data[0].result === "");
    r = await ask(bob, "list-sources");
    check("bob sees his alone", r.result === 0 && same(r.data.map((s) => s.source), ["manual"]));
    r = await ask(eve, "list-sources");
    check("eve, who can read nothing, sees none", r.result === 0 && same(r.data, []));

    r = await ask(ana, "list-documents", {source: "team"});
    const list = r.data;
    check("the documents: no image, hidden, excluded, big, binary nor link",
        r.result === 0 && same(paths_of(list.documents), TEAM));
    const title_of = (path) => {
        return list.documents.find((document) => {
            return document.path === path;
        }).title;
    };
    check("the titles: the first heading, and not one in a block of code",
        title_of(`states/${MARK}-dev.md`) === "State of dev" && title_of("requests/one.md") === "The `one` request" &&
        title_of("states/travel.md") === "");
    check("the ones that are not served, and why",
        same(list.skipped.map((s) => [s.path, s.cause]).sort(), [
            [`${MARK}-big.md`, "too-big"], [`${MARK}-binary.md`, "not-text"], ["caf?.md", "bad-name"],
        ]));
    check("the home page: its sections, with the start of each document",
        same(list.home.map((s) => [s.title, paths_of(s.documents)]), [
            ["States", [`states/${MARK}-dev.md`, "states/travel.md"].sort()],
            ["Requests", ["requests/one.md"]],
        ]) &&
        list.home[1].documents[0].opening === "Do it.\n");

    r = await ask(ana, "get-document", {source: "team", document: `states/${MARK}-dev.md`});
    check("a document is given as it is in the repository", r.result === 0 && r.data.content === DEV);
    for(const path of ["with space and ñ.md", "back`tick.md"]) {
        r = await ask(ana, "get-document", {source: "team", document: path});
        check(`and so is '${path}'`, r.result === 0 && r.data.content.startsWith(`# ${MARK}`));
    }
    for(const path of ["link.md", "../../../etc/passwd", ".github/hidden.md", "excluded/one.md", ""]) {
        r = await ask(ana, "get-document", {source: "team", document: path});
        check(`'${path}' is not a document`, r.result < 0 && !r.data);
    }

    r = await ask(bob, "list-documents", {source: "manual"});
    check("a directory of the node: its documents, and no link",
        r.result === 0 && same(paths_of(r.data.documents), ["part/two.txt", "start.md"]));
    check("and the one that it cannot give, by its name",
        same(r.data.skipped.map((s) => [s.path, s.cause]), [["caf?.md", "bad-name"]]));

    /*
     *  What is not theirs
     */
    for(const command of ["list-documents", "get-document", "refresh-source"]) {
        const kw = {document: "README.md"};
        const no_right = await ask(bob, command, {source: "team", ...kw});
        const no_source = await ask(bob, command, {source: "none", ...kw});
        check(`${command} of a source that bob cannot read: the answer of one that does not exist`,
            no_right.result < 0 && !no_right.data &&
            no_right.comment.replace("team", "X") === no_source.comment.replace("none", "X"));
    }
    r = await ask(ana, "nodes", {topic_name: "documents"}, "treedb_doccenter");
    check("the store itself is closed to ana", r.result < 0 && !r.data);
    r = await ask(ana, "users", {}, "authz");
    check("and so are the users", r.result < 0 && !r.data);
    r = await ask(ana, "view-config", {}, "__yuno__");
    check("and the configuration", r.result < 0 && !r.data);
}

/*
 *  The commands of the page of doccenter, "Who can read", with the session of the
 *  reader open all the time
 */
async function a_reader_comes_and_goes(root)
{
    const username = "pat@example.com";
    const pat_is = {username, role: "roles^reader-team^users", password: PASSWORD, hashIterations: 1000};
    const link = (command, role) => {
        return ask(root, command, {
            parent_ref: `roles^${role}^users`, child_ref: `users^${username}`
        }, "treedb_authzs");
    };
    const sources_of = async (session) => {
        return (await ask(session, "list-sources")).data.map((s) => s.source).sort();
    };

    check("nobody enters before they are a user", await user("pat") === null);
    let r = await ask(root, "create-user", pat_is, "authz");
    check("a new reader, while the yuno runs", r.result === 0);
    const pat = await user("pat");
    check("enters, and reads that source alone", pat !== null && same(await sources_of(pat), ["team"]));
    r = await ask(root, "create-user", {...pat_is, role: "roles^reader-manual^users"}, "authz");
    check("create-user does not change who is there", r.result < 0 && same(await sources_of(pat), ["team"]));

    r = await link("link-nodes", "reader-manual");
    check("one role more: the two sources, in the same session",
        r.result === 0 && same(await sources_of(pat), ["manual", "team"]));
    r = await link("unlink-nodes", "reader-team");
    check("one role less: that source is not there",
        r.result === 0 && same(await sources_of(pat), ["manual"]));
    r = await ask(pat, "get-document", {source: "team", document: "README.md"});
    check("and no document of it is given", r.result < 0 && !r.data);

    r = await ask(root, "disable-user", {username}, "authz");
    check("disabled: the open session ends", r.result === 0 && await wait_for("the session goes on", () => pat.closed));
    check("and there is no other", await user("pat") === null);
    r = await ask(root, "enable-user", {username}, "authz");
    const again = await user("pat");
    check("enabled: with the roles of before",
        r.result === 0 && again !== null && same(await sources_of(again), ["manual"]));

    r = await ask(root, "delete-user", {username}, "authz");
    check("who has roles is not deleted without force", r.result < 0 && !again.closed);
    r = await ask(root, "delete-user", {username, force: true}, "authz");
    check("deleted with it: the open session ends",
        r.result === 0 && await wait_for("the session goes on", () => again.closed));
    check("and there is no other", await user("pat") === null);

    /*
     *  A user of the configuration
     */
    const seed = "first@example.com";
    r = await ask(root, "delete-user", {username: seed, force: true}, "authz");
    check("a user of initial_load is never deleted", r.result < 0);
    r = await ask(root, "set-user-pwd", {username: seed, password: PASSWORD, hashIterations: 1000}, "authz");
    const first = await user("first");
    check("that user enters", r.result === 0 && first !== null);
    r = await ask(root, "disable-user", {username: seed}, "authz");
    check("but can be disabled: the open session ends",
        r.result === 0 && await wait_for("the session goes on", () => first.closed));
    check("and there is no other", await user("first") === null);
}

async function what_changes(ana, bob)
{
    subscribe(ana, "EV_SOURCE_UPDATED");
    subscribe(bob, "EV_SOURCE_UPDATED");
    const spy = await user("ana");
    subscribe(spy, "EV_TREEDB_NODE_UPDATED", "treedb_doccenter");
    for(let i = 0; i < 100 && !spy.closed; i++) {
        await sleep(20);
    }
    check("who asks for the events of the store is thrown out", spy.closed && spy.events.length === 0);

    let u = await refresh(ana, "team");
    check("a read with nothing new changes nothing", u.source === "team" && u.changed === false && u.result === "");
    let r = await ask(ana, "refresh-source", {source: "team"});
    check("a second one at once is not done", r.result === 0 && r.data.reading === false);

    const before = (await ask(ana, "list-documents", {source: "team"})).data;
    write("states/travel.md", `# Travel\n\nA ${MARK} change.\n`);
    write("new.md", `# New ${MARK}\n`);
    git("rm", "-q", "requests/one.md");
    commit_date = SECOND_DATE;
    const commit = push("second");
    commit_date = "";
    u = await refresh(ana, "team");
    check("a commit: the event says it", u.changed === true && u.commit === commit && u.result === "");
    const after = (await ask(ana, "list-documents", {source: "team"})).data;
    check("one document less and one more", same(paths_of(after.documents),
        [...TEAM.filter((path) => path !== "requests/one.md"), "new.md"].sort()));
    r = await ask(ana, "get-document", {source: "team", document: "states/travel.md"});
    check("and the one that changed has its new content", r.data.content === `# Travel\n\nA ${MARK} change.\n`);
    r = await ask(ana, "get-document", {source: "team", document: "requests/one.md"});
    check("the one that was deleted is not given", r.result < 0);
    const changed_at = (list, path) => {
        return list.documents.find((document) => {
            return document.path === path;
        }).changed_at;
    };
    check("a document has the date of the commit that changed it",
        changed_at(before, "states/travel.md") === epoch(FIRST_DATE) &&
        changed_at(after, "README.md") === epoch(FIRST_DATE) &&
        changed_at(after, "states/travel.md") === epoch(SECOND_DATE) &&
        changed_at(after, "new.md") === epoch(SECOND_DATE));
    r = await ask(bob, "list-documents", {source: "manual"});
    check("or the date of its file", changed_at(r.data, "start.md") === epoch(SECOND_DATE));

    renameSync(REPO, REPO + ".away");
    u = await refresh(ana, "team");
    check("the repository is not there: said, with what git says",
        u.result === "fetch-failed" && u.comment !== "" && u.changed === false && u.failed_at > 0);
    r = await ask(ana, "get-document", {source: "team", document: "new.md"});
    check("and the last documents go on being given", r.result === 0);
    renameSync(REPO + ".away", REPO);
    u = await refresh(ana, "team");
    check("it is there again", u.result === "" && u.failed_at === 0);

    writeFileSync("/yuneta/manual/start.md", "# Start again\n");
    u = await refresh(bob, "manual");
    check("a change in the directory", u.source === "manual" && u.changed === true);
    check("bob heard nothing of the source of ana, nor ana of his",
        !bob.events.some((iev) => iev.kw.source === "team") &&
        !ana.events.some((iev) => iev.kw.source === "manual"));
    return commit;
}

/*
 *  Two reads asked for at once must not find the same wait
 */
async function first_read_is_done(session, source)
{
    for(let i = 0; i < 300; i++) {
        const r = await ask(session, "list-sources");
        const row = r.data.find((s) => {
            return s.source === source;
        });
        if(row.read_at > 0) {
            return row;
        }
        await sleep(100);
    }
    throw new Error("the first read of " + source + " does not end");
}

/*
 *  A read that ends with a commit that the list did not have
 */
async function refresh_by_list(session, source)
{
    await sleep(1100);
    const before = (await ask(session, "list-sources")).data[0].commit;
    await ask(session, "refresh-source", {source});
    for(let i = 0; i < 100; i++) {
        if((await ask(session, "list-sources")).data[0].commit !== before) {
            return;
        }
        await sleep(100);
    }
    throw new Error("the read of " + source + " does not end");
}

const user = (name) => {
    return connect(DOCS, name + "@example.com", PASSWORD);
};

async function first_start(commit)
{
    const doccenter = run("doccenter", "doccenter.log", "doccenter.json", "local_root.json");
    const root = await connect(DOCS, "yuneta");
    await make_users(root);
    await first_read_is_done(root, "team");
    await first_read_is_done(root, "manual");
    const [ana, bob, eve] = [await user("ana"), await user("bob"), await user("eve")];
    await who_reads_what(root, ana, bob, eve, commit);
    await a_reader_comes_and_goes(root);
    const second = await what_changes(ana, bob);

    /*
     *  Stopped in the middle of a read
     */
    await sleep(1100);
    write("new.md", `# New ${MARK} again\n`);
    push("third");
    await ask(ana, "refresh-source", {source: "team"});
    await stop("doccenter, in the middle of a read,", doccenter);
    return second;
}

/***************************************************************
 *      The repository in memory, when a read does not end
 ***************************************************************/
const in_memory = () => {
    return readdirSync("/dev/shm").filter((name) => {
        return join("/dev/shm", name) !== TREE;
    });
};

function processes_of_a_read()
{
    return readdirSync("/proc").filter((pid) => {
        try {
            return /^[0-9]+$/.test(pid) && /git|-fetch\.sh/.test(readFileSync(`/proc/${pid}/cmdline`, "utf8"));
        } catch(e) {
            return false;   // it ended just now
        }
    });
}

async function wait_for(what, condition, seconds = 15)
{
    for(let i = 0; i < seconds * 50; i++) {
        if(condition()) {
            return true;
        }
        await sleep(20);
    }
    console.log(`      waited ${seconds} s: ${what}`);
    return false;
}

/*
 *  git waits in the middle of the clone: a document of the remote is a fifo
 *  where nobody writes
 */
function block_clone(path)
{
    const digest = git("rev-parse", `HEAD:${path}`);
    const file = join(REPO, "objects", digest.slice(0, 2), digest.slice(2));
    renameSync(file, file + ".away");
    execFileSync("mkfifo", [file]);
    return () => {
        rmSync(file);
        renameSync(file + ".away", file);
    };
}

async function nothing_goes_on(what)
{
    check(`${what}: git ends`, await wait_for("git goes on", () => processes_of_a_read().length === 0, 3));
    await sleep(200);
    check(`${what}: and the repository is not in memory`, same(in_memory(), []));
}

/*
 *  A source with a memory_path of its own goes out of the configuration after
 *  a read that a dead yuno left there: the yuno knows the directory of its
 *  last start. Up to 7.48.1 what was there stayed
 */
async function a_memory_path_of_its_own(config_without)
{
    const own = "/dev/shm/own";
    const left = join(own, "doccenter^docs^sandbox^AbCdEf");
    mkdirSync(own);
    const config = JSON.parse(readFileSync(join(WORK, "doccenter.json"), "utf8"));
    config.global["doccenter.sources"][0].memory_path = own;
    writeFileSync(join(WORK, "other.json"), JSON.stringify(config));
    let doccenter = run("doccenter", "other.log", "other.json");
    const ana = await user("ana");
    await first_read_is_done(ana, "team");
    await stop("doccenter", doccenter);

    mkdirSync(join(left, "repository"), {recursive: true});
    writeFileSync(join(WORK, "other.json"), JSON.stringify(config_without));
    doccenter = run("doccenter", "other.log", "other.json");
    check("what was left in the memory_path of a source that is not there is removed",
        await wait_for("it is there", () => !existsSync(left)));
    const bob = await user("bob");
    await first_read_is_done(bob, "manual");
    await stop("doccenter", doccenter);
    rmSync(own, {recursive: true});
}

async function reads_that_do_not_end()
{
    const in_a_clone = () => {
        const [name] = in_memory();
        return name && existsSync(join("/dev/shm", name, "repository"));
    };
    write("slow.md", `# Slow ${MARK}\n`);
    push("slow");
    const unblock = block_clone("slow.md");

    let doccenter = run("doccenter", "restarted.log", "doccenter.json");
    check("a read is in the middle of its clone", await wait_for("no clone", in_a_clone));
    check("in a directory of the yuno alone", in_memory().every((name) => {
        return name.startsWith("doccenter^docs^sandbox^") && (statSync(join("/dev/shm", name)).mode & 0o777) === 0o700;
    }));
    await stop("doccenter, in the middle of a clone,", doccenter);
    await nothing_goes_on("after its end");

    const config = JSON.parse(readFileSync(join(WORK, "doccenter.json"), "utf8"));
    config.global["doccenter.sources"][0].net_timeout = 1;
    writeFileSync(join(WORK, "other.json"), JSON.stringify(config));
    doccenter = run("doccenter", "other.log", "other.json");
    const ana = await user("ana");
    let row = {};
    for(let i = 0; i < 300 && !row.result; i++) {
        await sleep(50);
        row = (await ask(ana, "list-sources")).data[0];
    }
    check("a remote that does not answer in time: said", row.result === "timeout");
    await nothing_goes_on("after that");
    await stop("doccenter", doccenter);

    doccenter = run("doccenter", "restarted.log", "doccenter.json");
    check("another read in its clone", await wait_for("no clone", in_a_clone));
    doccenter.kill("SIGKILL");
    await doccenter.ended;
    check("killed there, git ends too",
        await wait_for("git goes on", () => processes_of_a_read().length === 0, 5));
    check("and the directory of the read is left", in_memory().length === 1);

    unblock();
    git("rm", "-q", "slow.md");
    const commit = push("no slow");
    const config2 = JSON.parse(readFileSync(join(WORK, "doccenter.json"), "utf8"));
    config2.global["doccenter.sources"].shift();
    writeFileSync(join(WORK, "other.json"), JSON.stringify(config2));
    doccenter = run("doccenter", "other.log", "other.json");
    check("the next start removes it, also when its source is not there",
        await wait_for("it is there", () => in_memory().length === 0));
    const bob = await user("bob");
    await first_read_is_done(bob, "manual");
    await stop("doccenter", doccenter);
    check("the documents of a source that is not there are said",
        /documents of a source that is not in the configuration.*"source": "team", "documents": [1-9]/s
            .test(readFileSync(join(WORK, "other.log"), "utf8")));

    await a_memory_path_of_its_own(config2);

    doccenter = run("doccenter", "restarted.log", "doccenter.json");
    const ana2 = await user("ana");
    row = await first_read_is_done(ana2, "team");
    check("and the next read is good", row.commit === commit && row.result === "");

    const before = (await ask(ana2, "list-documents", {source: "team"})).data;
    const repeated = push_repeated(["new.md", "README.md"]);
    await refresh_by_list(ana2, "team");
    row = (await ask(ana2, "list-sources")).data[0];
    const after = (await ask(ana2, "list-documents", {source: "team"})).data;
    check("a name that is twice in the repository is one document",
        row.commit === repeated && row.result === "" && same(paths_of(after.documents), paths_of(before.documents)));
    git("push", "-q", REPO, "+HEAD:main");
    await refresh_by_list(ana2, "team");
    await stop("doccenter", doccenter);
}

async function second_start()
{
    const doccenter = run("doccenter", "restarted.log", "doccenter.json");
    check("with the default configuration a local program is not root", !await connect(DOCS, "yuneta"));
    const ana = await user("ana");
    const row = await first_read_is_done(ana, "team");
    check("after a start the last commit is read", row.commit === git("rev-parse", "HEAD"));
    const r = await ask(ana, "get-document", {source: "team", document: "new.md"});
    check("and the document has it", r.data.content === `# New ${MARK} again\n`);
    await stop("doccenter", doccenter);
}

try {
    const commit = make_sources();
    await without_keys();
    await make_keys();
    await first_start(commit);
    await second_start();
    await reads_that_do_not_end();
    await with_another_configuration();
    await with_an_old_copy_of_the_keys();

    clear_text("the store", files_of("/yuneta/store"),
        [MARK, "State of dev", "travel", "Start here", "part/two"]);
    clear_text("the realm, with its scripts", files_of("/yuneta/realms/docs"), [MARK]);
    clear_text("the logs", ["doccenter.log", "restarted.log", "other.log"].map((log) => {
        return join(WORK, log);
    }), [MARK, PASSWORD]);
    rmSync(TREE, {recursive: true});
    check("nothing is left in the memory file system", same(readdirSync("/dev/shm"), []));
} catch(e) {
    check(`the test ends: ${e.stack}`, false);
}
if(failures) {
    console.log(`${failures} checks failed`);
}
process.exit(failures ? 1 : 0);
