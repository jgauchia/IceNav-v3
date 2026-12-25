/**
 * @file webpage.h
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Web file server page
 * @version 0.4.0
 * @date 2026-12
 */

const char index_html[] = R"rawliteral(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>IceNav File Server</title>
<link rel="icon" href="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24'><path fill='%231d7be0' d='M22 2 14 22l-3-9-9-3z'/></svg>">
<style>
:root { color-scheme: dark; font-family: system-ui, sans-serif; }
* { box-sizing: border-box; }
[hidden] { display: none !important; }
body { margin: 0; background: #0b1a2b; color: #e6edf3; }
main { max-width: 52rem; min-height: 100vh; margin: 0 auto; padding: 1rem 1.2rem; background: #101c2b; border: solid #24374d; border-width: 0 1px; }
header { padding-bottom: .75rem; border-bottom: 1px solid #1b2b3d; text-align: center; }
/* The logo has a black background: lighten leaves only the letters on the panel */
header img { display: block; max-width: 100%; height: auto; margin: 0 auto .5rem; mix-blend-mode: lighten; }
h1 { margin: 0; font-size: 1.2rem; }
.hint { margin: .3rem 0 0; font-size: .82rem; color: #93a6bb; }
.row { display: flex; gap: .5rem; align-items: center; justify-content: space-between; font-size: .78rem; color: #b7c7d8; }
.bar { height: .5rem; margin: .3rem 0 .9rem; overflow: hidden; background: #0a1420; border: 1px solid #24374d; border-radius: 999px; }
.bar div { width: 0; height: 100%; background: #4a86c8; }
.bar.unknown div { width: 100%; background: repeating-linear-gradient(115deg, #22405f 0 .5rem, #3f6ea8 .5rem 1rem); background-size: 200% 100%; animation: sweep 1.1s linear infinite; }
@keyframes sweep { to { background-position: -2rem 0; } }
#card { margin-top: .9rem; }
.tools { display: flex; gap: .4rem; }
.tools button { flex: 1; }
button, a.button { display: inline-flex; gap: .3rem; align-items: center; justify-content: center; padding: .45rem .7rem; font: inherit; font-size: .85rem; color: #cfe3f7; background: #1b3855; border: 1px solid #3f6ea8; border-radius: 4px; text-decoration: none; cursor: pointer; }
button:hover, a.button:hover { background: #24476b; }
button.main { font-weight: 600; color: #06172b; background: #4f9bf0; border-color: #4f9bf0; }
button.main:hover { background: #74b3f5; }
button.delete { color: #ffc6c6; background: #3d1f22; border-color: #7a2f2f; }
button.delete:hover { background: #57292d; }
button:disabled { opacity: .5; cursor: default; }
#status { min-height: 1.3em; margin: .7rem 0; font-weight: 600; font-size: .85rem; color: #cfe3f7; overflow-wrap: anywhere; white-space: pre-line; }
#status.done { color: #6fb3f5; }
#status.failed { color: #ff9f9f; }
#detail { min-width: 0; overflow-wrap: anywhere; }
#path { padding-top: .9rem; border-top: 1px solid #1b2b3d; font-family: monospace; font-size: .85rem; overflow-wrap: anywhere; }
#path a { color: #8fb8e8; }
#list { margin: .6rem 0; background: #0a1420; border: 1px solid #24374d; border-radius: 4px; }
#list.drop { background: #16304d; border-color: #4f9bf0; }
.item { display: flex; gap: .5rem; align-items: center; min-height: 2.7rem; padding: .3rem .6rem; border-bottom: 1px solid #1b2b3d; font-size: .85rem; }
.item:last-child { border-bottom: 0; }
.item .text { display: flex; flex: 1; gap: .1rem .6rem; align-items: center; min-width: 0; }
.item .name { flex: 1; min-width: 0; overflow-wrap: anywhere; }
.item .name a { color: #cfe3f7; font-weight: 600; text-decoration: none; }
.item .size { font-family: monospace; font-size: .78rem; color: #93a6bb; }
.item .button, .item button { flex: 0 0 auto; padding: .3rem .5rem; font-size: .75rem; }
.item .get { min-width: 4rem; }
svg { flex: 0 0 auto; width: 1rem; height: 1rem; fill: none; stroke: currentColor; stroke-width: 2; stroke-linecap: round; stroke-linejoin: round; }
#pager { display: flex; gap: .4rem; align-items: center; }
#pager span { flex: 1; text-align: center; font-size: .78rem; color: #93a6bb; }
.busy .tools, .busy #path, .busy #list, .busy #pager { opacity: .5; pointer-events: none; }
@media (max-width: 32rem) { .item .text { flex-direction: column; align-items: stretch; } }
</style>
</head>
<body>
<svg hidden>
<symbol id="folder" viewBox="0 0 24 24"><path d="M3 6h6l2 3h10v10H3z"/></symbol>
<symbol id="file" viewBox="0 0 24 24"><path d="M6 3h8l4 4v14H6zM14 3v4h4"/></symbol>
<symbol id="get" viewBox="0 0 24 24"><path d="M12 4v11m-5-5 5 5 5-5M5 20h14"/></symbol>
<symbol id="delete" viewBox="0 0 24 24"><path d="M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13"/></symbol>
</svg>
<main>
<header><img src="/logo" width="300" height="84" alt="IceNav"><h1>File server</h1><p class="hint" id="firmware">&nbsp;</p></header>
<section id="card">
<div class="row"><span id="used">&nbsp;</span><span id="free"></span></div>
<div class="bar"><div id="usedBar"></div></div>
</section>
<div class="tools">
<button class="main" onclick="$('picker').click()">Upload files</button>
<button onclick="load(page)">Refresh</button>
<button onclick="reboot()">Reboot</button>
<input type="file" id="picker" multiple hidden>
</div>
<p id="status"></p>
<section id="progress" hidden>
<div class="row"><span id="detail"></span><button id="cancel">Cancel</button></div>
<div class="bar" id="bar"><div id="fill"></div></div>
</section>
<div id="path"></div>
<div id="list"></div>
<div id="pager" hidden>
<button id="first">First</button><button id="previous">Prev</button><span id="pageText"></span><button id="next">Next</button><button id="last">Last</button>
</div>
<p class="hint">Drop files or folders anywhere on the page to upload them to this folder.</p>
</main>
<script>
const MAX_PATH = 480;
const NEEDS_REBOOT = /^\/(MAP|NAVMAP|PMTILES|ROUTE)\//i;

let page = 0;
let freeBytes = 0;
let busy = false;

function $(id)
{
    return document.getElementById(id);
}

function sleep(ms)
{
    return new Promise((resolve) => setTimeout(resolve, ms));
}

function sizeText(bytes)
{
    const units = ["B", "KB", "MB", "GB"];
    let unit = 0;
    while (bytes >= 1024 && unit < units.length - 1)
    {
        bytes /= 1024;
        unit++;
    }
    return bytes.toFixed(unit ? 2 : 0) + " " + units[unit];
}

function filesText(count)
{
    return count + (count === 1 ? " file" : " files");
}

function say(text, state = "")
{
    $("status").textContent = text;
    $("status").className = state;
}

// Without a fraction the bar only shows that something is going on
function showProgress(title, detail, fraction = null)
{
    say(title);
    $("detail").textContent = detail;
    $("bar").classList.toggle("unknown", fraction === null);
    $("fill").style.width = fraction === null ? "" : 100 * fraction + "%";
}

function fileUrl(path)
{
    return "/file?path=" + encodeURIComponent(path);
}

async function ask(url, options = {})
{
    let response;
    try
    {
        response = await fetch(url, options);
    }
    catch (error)
    {
        throw new Error("No answer from the device");
    }
    if (!response.ok)
        throw new Error(await response.text() || "Error " + response.status);
    return response;
}

// The folder lives in the address, so each tab has its own and reloading keeps it
function currentDir()
{
    return decodeURIComponent(location.hash.slice(1)).replace(/\/+$/, "");
}

function dirLink(path, text)
{
    const link = document.createElement("a");
    link.href = "#" + path.split("/").map(encodeURIComponent).join("/");
    link.textContent = text;
    return link;
}

function icon(name)
{
    const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
    const use = document.createElementNS("http://www.w3.org/2000/svg", "use");
    use.setAttribute("href", "#" + name);
    svg.append(use);
    return svg;
}

function showCard(data)
{
    const used = data.total - data.free;
    freeBytes = data.free;
    $("firmware").textContent = "Firmware " + data.firmware;
    $("used").textContent = data.total ? data.card + " · " + sizeText(used) + " of " + sizeText(data.total) + " used" : "No SD card";
    $("free").textContent = data.total ? sizeText(data.free) + " free" : "";
    $("usedBar").style.width = data.total ? 100 * used / data.total + "%" : "0";
}

function showPath(dir)
{
    const parts = dir.split("/").slice(1);
    $("path").replaceChildren(dirLink("/", "SD"));
    parts.forEach((part, i) => $("path").append(" / ", dirLink("/" + parts.slice(0, i + 1).join("/"), part)));
}

function fileRow(dir, entry)
{
    const path = dir + "/" + entry.name;
    const row = document.createElement("div");
    const text = document.createElement("div");
    const name = document.createElement("span");
    const get = document.createElement(entry.dir ? "button" : "a");
    const del = document.createElement("button");

    row.className = "item";
    text.className = "text";
    name.className = "name";
    name.append(entry.dir ? dirLink(path, entry.name) : entry.name);
    text.append(name);
    get.className = "button get";
    get.append(icon("get"));
    if (entry.dir)
    {
        get.title = "Download the folder as a ZIP";
        get.append("ZIP");
        get.onclick = () => downloadFolder(path, entry.name);
    }
    else
    {
        const size = document.createElement("span");
        size.className = "size";
        size.textContent = sizeText(entry.size);
        text.append(size);
        get.title = "Download";
        get.href = fileUrl(path);
        get.download = entry.name;
    }
    del.className = "delete";
    del.title = "Delete";
    del.append(icon("delete"));
    del.onclick = () => remove(path, entry);
    row.append(icon(entry.dir ? "folder" : "file"), text, get, del);
    return row;
}

function showPager(data)
{
    page = data.page;
    $("pager").hidden = data.pages < 2;
    $("pageText").textContent = "Page " + (page + 1) + " of " + data.pages;
    $("first").disabled = $("previous").disabled = page === 0;
    $("next").disabled = $("last").disabled = page >= data.pages - 1;
    $("first").onclick = () => load(0);
    $("previous").onclick = () => load(page - 1);
    $("next").onclick = () => load(page + 1);
    $("last").onclick = () => load(data.pages - 1);
}

async function load(wanted, keepStatus = false)
{
    const dir = currentDir();
    showPath(dir);
    try
    {
        const response = await ask("/list?dir=" + encodeURIComponent(dir || "/") + "&page=" + wanted);
        const data = await response.json();
        // Another folder was opened while this one was on its way
        if (dir !== currentDir())
            return;
        showCard(data);
        showPager(data);
        $("list").replaceChildren(...data.files.map((entry) => fileRow(dir, entry)));
        if (!data.files.length)
            $("list").innerHTML = "<div class='item hint'>Empty folder</div>";
        if (!keepStatus)
            say("");
    }
    catch (error)
    {
        $("list").replaceChildren();
        $("pager").hidden = true;
        if (!keepStatus)
            say(error.message, "failed");
    }
}

// The device does one thing at a time: the page waits with it. work() returns the text and the state to show
async function runJob(work, canCancel)
{
    if (busy)
        return;
    const control = new AbortController();
    let result;
    busy = true;
    document.body.classList.add("busy");
    $("cancel").hidden = !canCancel;
    $("cancel").onclick = () => control.abort();
    $("progress").hidden = false;
    try
    {
        result = await work(control.signal);
    }
    catch (error)
    {
        result = [control.signal.aborted ? "Cancelled" : error.message, "failed"];
    }
    $("progress").hidden = true;
    say(...result);
    await load(page, true);
    document.body.classList.remove("busy");
    busy = false;
}

function sendFile(file, path, signal, onProgress)
{
    return new Promise((resolve, reject) =>
    {
        const request = new XMLHttpRequest();
        const cancel = () => request.abort();
        request.open("PUT", fileUrl(path));
        request.upload.onprogress = (event) => onProgress(event.loaded);
        request.onload = () => resolve(request.status === 200 ? "" : request.responseText || "error " + request.status);
        request.onerror = () => reject(new Error("Connection lost"));
        request.onabort = () => reject(new Error("Cancelled"));
        request.onloadend = () => signal.removeEventListener("abort", cancel);
        signal.addEventListener("abort", cancel);
        request.send(file);
    });
}

function upload(files)
{
    const total = files.reduce((sum, item) => sum + item.file.size, 0);
    if (!files.length || busy)
        return;
    if (total > freeBytes && !confirm("The files take " + sizeText(total) + " and the card has " + sizeText(freeBytes) + " free. Upload them anyway?"))
        return;
    runJob(async (signal) =>
    {
        const failed = [];
        let sent = 0;
        let saved = 0;
        let ending = "";
        let needsReboot = false;
        for (const [i, { file, path }] of files.entries())
        {
            const show = (loaded) => showProgress("Uploading " + (i + 1) + " of " + files.length,
                path.split("/").pop() + " · " + sizeText(loaded) + " of " + sizeText(file.size), total ? (sent + loaded) / total : 0);
            let error = "the name is too long";
            show(0);
            if (encodeURIComponent(path).length <= MAX_PATH)
            {
                try
                {
                    error = await sendFile(file, path, signal, show);
                }
                catch (stopped)
                {
                    ending = stopped.message + ". ";
                    break;
                }
            }
            sent += file.size;
            if (error)
                failed.push(path.split("/").pop() + ": " + error);
            else
            {
                saved++;
                needsReboot ||= NEEDS_REBOOT.test(path);
            }
        }
        let text = ending + saved + " of " + filesText(files.length) + " uploaded";
        if (needsReboot)
            text += ". Reboot the device to use the new maps and routes";
        if (failed.length)
            text += "\n" + failed.slice(0, 10).join("\n") + (failed.length > 10 ? "\nand " + (failed.length - 10) + " more" : "");
        return [text, saved === files.length ? "done" : "failed"];
    }, true);
}

async function collectFiles(entry, base, files)
{
    const path = base + "/" + entry.name;
    if (entry.isFile)
    {
        files.push({ file: await new Promise((resolve, reject) => entry.file(resolve, reject)), path });
        return;
    }
    // A folder comes in batches of up to 100: ask until there are no more
    const reader = entry.createReader();
    let batch;
    do
    {
        batch = await new Promise((resolve, reject) => reader.readEntries(resolve, reject));
        for (const child of batch)
            await collectFiles(child, path, files);
    }
    while (batch.length);
}

async function dropFiles(items)
{
    const dir = currentDir();
    const files = [];
    // The entries are only available during the event, before the first await
    const entries = [...items].map((item) => item.webkitGetAsEntry()).filter(Boolean);
    try
    {
        for (const entry of entries)
            await collectFiles(entry, dir, files);
        upload(files);
    }
    catch (error)
    {
        say("The files could not be read: " + error.message, "failed");
    }
}

// The device answers with the number of deleted files as it goes, and ends with "ok" or with what failed
function remove(path, entry)
{
    if (busy || !confirm("Delete " + entry.name + (entry.dir ? " and everything in it?" : "?")))
        return;
    runJob(async () =>
    {
        showProgress("Deleting " + entry.name, "");
        const response = await ask(fileUrl(path), { method: "DELETE" });
        const reader = response.body.getReader();
        const decoder = new TextDecoder();
        let pending = "";
        let ending = "the connection was lost";
        for (;;)
        {
            const { done, value } = await reader.read();
            if (done)
                break;
            pending += decoder.decode(value, { stream: true });
            const lines = pending.split("\n");
            pending = lines.pop();
            for (const line of lines)
            {
                if (/^\d+$/.test(line))
                    showProgress("Deleting " + entry.name, filesText(Number(line)) + " deleted");
                else
                    ending = line;
            }
        }
        if (ending !== "ok")
            return [entry.name + " could not be deleted: " + ending, "failed"];
        return ["Deleted " + entry.name, "done"];
    }, false);
}

function loadZipLibrary()
{
    return new Promise((resolve, reject) =>
    {
        if (window.JSZip)
            return resolve();
        const script = document.createElement("script");
        script.src = "/jszip";
        script.onload = resolve;
        script.onerror = () => reject(new Error("The ZIP library could not be loaded"));
        document.head.append(script);
    });
}

function downloadFolder(path, name)
{
    runJob(async (signal) =>
    {
        showProgress("Reading " + name, "");
        await loadZipLibrary();
        const tree = await (await ask("/tree?dir=" + encodeURIComponent(path), { signal })).text();
        const files = tree.split("\n").filter(Boolean).map((line) => line.split("|"));
        const total = files.reduce((sum, [, size]) => sum + Number(size), 0);
        const zip = new JSZip();
        const failed = [];
        let received = 0;
        if (!files.length)
            return ["The folder has no files", "failed"];
        for (const [i, [file]] of files.entries())
        {
            const chunks = [];
            try
            {
                const response = await ask(fileUrl(path + "/" + file), { signal });
                const reader = response.body.getReader();
                for (;;)
                {
                    const { done, value } = await reader.read();
                    if (done)
                        break;
                    chunks.push(value);
                    received += value.length;
                    showProgress("Downloading " + (i + 1) + " of " + files.length,
                        file + " · " + sizeText(received) + " of " + sizeText(total), total ? Math.min(received / total, 1) : 0);
                }
                zip.file(name + "/" + file, new Blob(chunks));
            }
            catch (error)
            {
                if (signal.aborted)
                    throw error;
                failed.push(file + ": " + error.message);
            }
        }
        showProgress("Making the ZIP", name + ".zip");
        const link = document.createElement("a");
        link.href = URL.createObjectURL(await zip.generateAsync({ type: "blob", compression: "DEFLATE" }));
        link.download = name + ".zip";
        link.click();
        setTimeout(() => URL.revokeObjectURL(link.href), 60000);
        let text = name + ".zip has " + (files.length - failed.length) + " of " + filesText(files.length);
        if (failed.length)
            text += "\n" + failed.slice(0, 10).join("\n");
        return [text, failed.length ? "failed" : "done"];
    }, true);
}

function reboot()
{
    if (busy || !confirm("Reboot the device?"))
        return;
    runJob(async () =>
    {
        showProgress("Rebooting", "Waiting for the device");
        await ask("/reboot", { method: "PUT" });
        for (let i = 0; i < 45; i++)
        {
            await sleep(2000);
            try
            {
                if ((await fetch("/list?dir=/&page=0", { signal: AbortSignal.timeout(3000) })).ok)
                    return ["The device is back", "done"];
            }
            catch (error)
            {
                // Still down
            }
        }
        throw new Error("The device does not answer. Reload the page when it is back");
    }, false);
}

$("picker").onchange = () =>
{
    upload([...$("picker").files].map((file) => ({ file, path: currentDir() + "/" + file.name })));
    $("picker").value = "";
};
document.ondragover = (event) =>
{
    event.preventDefault();
    $("list").classList.toggle("drop", !busy);
};
document.ondragleave = (event) =>
{
    if (!event.relatedTarget)
        $("list").classList.remove("drop");
};
document.ondrop = (event) =>
{
    event.preventDefault();
    $("list").classList.remove("drop");
    if (!busy)
        dropFiles(event.dataTransfer.items);
};
window.onhashchange = () =>
{
    page = 0;
    if (!busy)
        load(0);
};
window.onbeforeunload = (event) =>
{
    if (busy)
        event.preventDefault();
};
load(0);
</script>
</body>
</html>
)rawliteral";
