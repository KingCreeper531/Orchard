// The covered-windows reporter extension (covered_windows.cpp) outside macOS: it must parse as
// part of the real reporter script, and its logic (which windows count as covered, how often
// they are captured, what is printed, switching itself off once) is run here against stubs of
// the ObjC bridge. Whether the bridge calls themselves work can only be seen on a Mac.
// Usage: node orchard_covered_windows_jxa_test.js <orchard_covered_windows_tests.exe> <window_streamer.cpp>
"use strict";
const { execFileSync } = require("child_process");
const fs = require("fs");

let failures = 0;
function check(cond, what) {
  if (!cond) { failures++; console.error("FAILED: " + what); }
}

const ext = execFileSync(process.argv[2], ["--print-jxa"], { encoding: "utf8", maxBuffer: 1 << 24 });
const src = fs.readFileSync(process.argv[3], "utf8");
const m = /kWindowScript = R"JXA\(([\s\S]*?)\)JXA"/.exec(src);
check(m, "kWindowScript found in window_streamer.cpp");
const base = m ? m[1] : "";
check(base.includes("/*ORCHARD_EXTENSIONS*/"), "reporter has the extension marker");
// Same composition as compose_reporter_script.
const script = base.replace("/*ORCHARD_EXTENSIONS*/", "try {\n" + ext + "\n} catch (e) {}\n");
try { new Function(script); } catch (e) { check(false, "composed reporter parses: " + e); }
try { new Function(ext); } catch (e) { check(false, "extension parses: " + e); }

// ---- stubs ------------------------------------------------------------------------------
let clock = 1000000;
Date.now = () => clock;

function makeEnv(opts) {
  opts = opts || {};
  const env = { lines: [], captures: [], pools: 0, drains: 0, listCalls: 0, raw: [], content: {}, tick: null };
  const pool = () => { env.pools++; return { get drain() { env.drains++; return undefined; } }; };
  const $ = function (o) { return o; };   // $({...}) -> NSDictionary
  $.NSAutoreleasePool = { get alloc() { return { get init() { return pool(); } }; } };
  $.CGWindowListCopyWindowInfo = () => { env.listCalls++; return "ref"; };
  if (!opts.noApi) {
    $.CGWindowListCreateImage = (rect, opt, wid, imgOpt) => {
      env.captures.push({ rect, opt, wid, imgOpt });
      if (opts.slowMs) clock += opts.slowMs;
      if (opts.nullImage) return null;
      return { wid, w: rect.size.width, h: rect.size.height };
    };
  }
  if (opts.preflight !== undefined) $.CGPreflightScreenCaptureAccess = () => opts.preflight;
  $.NSBitmapImageRep = { alloc: { initWithCGImage: (img) => {
    if (opts.throwRep) throw new Error("bridge said no");
    return {
      pixelsWide: img.w, pixelsHigh: img.h,
      colorAtXY: () => opts.blank ? { alphaComponent: 0 } : { alphaComponent: 1, redComponent: 1, greenComponent: 1, blueComponent: 1 },
      representationUsingTypeProperties: (type, props) => {
        check(type === 3 && props.NSImageCompressionFactor === 0.7, "JPEG at 0.7");
        return { length: opts.hugeJpeg ? 7 * 1024 * 1024 : 1000, isNil: () => false,
                 base64EncodedStringWithOptions: () => Buffer.from("jpeg " + img.wid + " v" + (env.content[img.wid] || 0)).toString("base64") };
      },
      isNil: () => false };
  } } };
  const ObjC = { castRefToObject: (r) => r, deepUnwrap: () => env.raw, unwrap: (x) => x };
  const out = (s) => env.lines.push(s);
  const orchardTick = [];
  const testHook = {};
  const skip = { "Dock": 1, "Window Server": 1 };
  const bid = (pid) => pid === 666 ? "__ORCHARD_RESTORE_PLACEHOLDER__" : "com.example." + pid;
  new Function("orchardTick", "out", "$", "ObjC", "f", "skip", "bid", "orchardCovTest", ext)(
    orchardTick, out, $, ObjC, { size: { width: 1920, height: 1080 } }, skip, bid, testHook);
  check(orchardTick.length === 1, "one tick function pushed");
  env.tick = orchardTick[0];
  env.api = testHook.api;
  return env;
}
function win(wid, pid, x, y, w, h, extra) {
  return Object.assign({ kCGWindowNumber: wid, kCGWindowOwnerPID: pid, kCGWindowLayer: 0, kCGWindowAlpha: 1,
                         kCGWindowOwnerName: "App" + pid, kCGWindowBounds: { X: x, Y: y, Width: w, Height: h } }, extra || {});
}

// ---- which windows are covered ----------------------------------------------------------
{
  const e = makeEnv();
  const { scan, pick } = e.api;
  const covered = (raw) => pick(scan(raw, { "Dock": 1 }, 1920, 1080, (p) => p === 666 ? "__ORCHARD_RESTORE_PLACEHOLDER__" : "x"), 1920, 1080).map((w) => w.wid);
  // raw lists are front to back
  check(covered([win(1, 10, 100, 100, 400, 300), win(2, 20, 300, 200, 400, 300)]).join() === "2", "overlapped by another app");
  check(covered([win(1, 10, 100, 100, 400, 300), win(2, 10, 300, 200, 400, 300)]).join() === "", "same app: not covered");
  check(covered([win(2, 20, 300, 200, 400, 300), win(1, 10, 100, 100, 400, 300)]).join() === "1", "front window never covered");
  check(covered([win(1, 10, 0, 0, 100, 100), win(2, 20, 127, 0, 100, 100)]).join() === "2", "within the side shadow (27 < 28)");
  check(covered([win(1, 10, 0, 0, 100, 100), win(2, 20, 128, 0, 100, 100)]).join() === "", "beyond the side shadow (28)");
  check(covered([win(1, 10, 0, 0, 100, 100), win(2, 20, 0, 143, 100, 100)]).join() === "2", "within the shadow below (43 < 44)");
  check(covered([win(1, 10, 0, 0, 100, 100), win(2, 20, 0, 144, 100, 100)]).join() === "", "beyond the shadow below (44)");
  check(covered([win(1, 10, 0, 0, 100, 100, { kCGWindowLayer: 101 }), win(2, 20, 111, 0, 100, 100)]).join() === "2", "a menu covers, smaller shadow (11 < 12)");
  check(covered([win(1, 10, 0, 0, 100, 100, { kCGWindowLayer: 101 }), win(2, 20, 112, 0, 100, 100)]).join() === "", "menu shadow 12");
  check(covered([win(1, 10, 0, 0, 400, 400, { kCGWindowOwnerName: "Dock" }), win(2, 20, 0, 0, 100, 100)]).join() === "", "skipped owners don't cover");
  check(covered([win(1, 10, 0, 0, 400, 400, { kCGWindowLayer: 25 }), win(2, 20, 0, 0, 100, 100)]).join() === "", "status layer doesn't cover");
  check(covered([win(1, 10, 0, 0, 400, 400, { kCGWindowAlpha: 0 }), win(2, 20, 0, 0, 100, 100)]).join() === "", "invisible doesn't cover");
  check(covered([win(1, 666, 0, 0, 400, 400), win(2, 20, 0, 0, 100, 100)]).join() === "", "frozen session previews don't cover");
  check(covered([win(1, 10, 0, 0, 400, 400), win(2, 20, 0, 0, 100, 100, { kCGWindowLayer: 101 })]).join() === "", "only app windows are captured");
  check(covered([win(1, 10, 0, 0, 400, 400), win(2, 20, 0, 0, 1921, 500)]).join() === "", "bigger than the screen: left alone");
  check(pick(scan([win(1, 10, 0, 0, 400, 400), win(2, 20, 0, 0, 3841, 500)], {}, 5120, 2880), 5120, 2880).length === 0, "over 3840 wide: left alone");
  check(pick(scan([win(1, 10, 0, 0, 400, 400), win(2, 20, 0, 0, 3840, 2400)], {}, 5120, 2880), 5120, 2880).length === 1, "3840x2400: captured");
  const many = [win(1, 10, 0, 0, 1900, 1000)];
  for (let i = 0; i < 7; i++) many.push(win(100 + i, 20 + i, 10 * i, 10 * i, 300, 200));
  check(covered(many).join() === "100,101,102,103", "at most 4, front first");
}

// ---- capture, send, rate ----------------------------------------------------------------
{
  const e = makeEnv();
  const A = () => win(1, 10, 100, 100, 400, 300), B = (w) => win(2, 20, 300, 200, w || 400, 300);
  e.raw = [A(), B()];
  e.tick(1);
  check(e.captures.length === 0 && e.listCalls === 0, "odd ticks do nothing");
  e.tick(2);
  check(e.captures.length === 1 && e.captures[0].wid === 2, "covered window captured");
  const c = e.captures[0];
  check(c.opt === 8 && c.imgOpt === 17 && c.rect.origin.x === 300 && c.rect.size.width === 400, "capture arguments");
  check(e.lines.length === 1 && /^I 2 400 300 [A-Za-z0-9+/]+=*$/.test(e.lines[0]), "I line: " + e.lines[0]);
  clock += 50; e.tick(4);
  check(e.captures.length === 1, "per-window rate: not again within 333 ms");
  clock += 400; e.tick(6);
  check(e.captures.length === 2 && e.lines.length === 1, "unchanged: captured, not sent");
  clock += 300; e.tick(8);
  check(e.captures.length === 2, "unchanged: backs off");
  e.content[2] = 1;
  clock += 400; e.tick(10);
  check(e.captures.length === 3 && e.lines.length === 2, "changed: sent");
  // Unchanged for a while: sent again on the heartbeat.
  let sentBefore = e.lines.length;
  for (let i = 0; i < 30; i++) { clock += 200; e.tick(12 + 2 * i); }
  check(e.lines.length - sentBefore >= 1 && e.lines.length - sentBefore <= 2, "heartbeat resend over 6 s: " + (e.lines.length - sentBefore));
  check(e.captures.length < 3 + 30, "fewer captures than looks");
  // Uncovered, then covered again: at once, even unchanged.
  e.raw = [win(1, 10, 1500, 800, 300, 200), B()];
  clock += 500; e.tick(100);
  e.raw = [A(), B()];
  sentBefore = e.lines.length;
  clock += 350; e.tick(102);
  check(e.lines.length === sentBefore + 1, "covered again: sent at once");
  // Resized: at once.
  e.raw = [A(), B(500)];
  clock += 150; e.tick(104);
  check(e.lines.length === sentBefore + 2 && / 500 300 /.test(e.lines[e.lines.length - 1]), "resized: sent at once");
  check(e.pools > 0 && e.pools === e.drains, "every autorelease pool drained: " + e.pools + "/" + e.drains);
  check(!e.lines.some((l) => l.startsWith("Icap")), "no Icap when capture works");
  // Nothing covered: no capture, and the window list is read less often.
  e.raw = [win(1, 10, 0, 0, 100, 100), win(2, 20, 1000, 600, 100, 100)];
  const n0 = e.captures.length, l0 = e.listCalls;
  for (let i = 0; i < 20; i++) { clock += 50; e.tick(200 + 2 * i); }
  check(e.captures.length === n0 && e.listCalls - l0 <= 5, "idle: looks " + (e.listCalls - l0));
}

// ---- covered but unchanged: the window list isn't read for nothing --------------------------
{
  const e = makeEnv();
  e.raw = [win(1, 10, 100, 100, 400, 300), win(2, 20, 300, 200, 400, 300)];
  for (let i = 0; i < 10; i++) { clock += 50; e.tick(2 * i); }      // settle into the back-off
  const l0 = e.listCalls, c0 = e.captures.length;
  for (let i = 0; i < 40; i++) { clock += 50; e.tick(100 + 2 * i); } // 2 s
  check(e.listCalls - l0 <= 8, "unchanged covered window: looks in 2 s " + (e.listCalls - l0));
  check(e.captures.length - c0 >= 1, "still captured now and then");
}

// ---- several covered windows share the budget, one capture per look ----------------------
{
  const e = makeEnv();
  e.raw = [win(1, 10, 0, 0, 1900, 1000)];
  for (let i = 0; i < 4; i++) e.raw.push(win(100 + i, 20 + i, 10 * i, 10 * i, 300, 200));
  for (let i = 0; i < 4; i++) { e.tick(2 + 2 * i); clock += 101; }
  check(e.captures.length === 4 && new Set(e.captures.map((c) => c.wid)).size === 4, "each covered window in turn");
}

// ---- capture doesn't work: one Icap, then off ---------------------------------------------
function failing(opts, reason, imagesOk) {
  const e = makeEnv(opts);
  e.raw = [win(1, 10, 100, 100, 400, 300), win(2, 20, 300, 200, 400, 300), win(3, 30, 320, 220, 400, 300)];
  for (let i = 0; i < 200; i++) { clock += 250; e.tick(2 * i); }
  const icap = e.lines.filter((l) => l.startsWith("Icap"));
  check(icap.length === 1 && icap[0].startsWith("Icap " + reason), reason + ": one Icap line, got " + JSON.stringify(icap));
  if (!imagesOk) check(!e.lines.some((l) => l.startsWith("I ")), reason + ": no image");
  check(e.captures.length <= 3, reason + ": stops capturing (" + e.captures.length + ")");
  check(e.pools === e.drains, reason + ": pools drained");
  return e;
}
{
  const e = failing({ noApi: true }, "unavailable");
  check(e.listCalls === 0, "unavailable: doesn't even read the window list");
  failing({ preflight: false }, "no-screen-recording-permission");
  failing({ nullImage: true }, "null-image");
  failing({ blank: true }, "blank-image");
  failing({ throwRep: true }, "error");
  failing({ slowMs: 2000 }, "slow", true);
  // Preflight says yes: works.
  const ok = makeEnv({ preflight: true });
  ok.raw = [win(1, 10, 100, 100, 400, 300), win(2, 20, 300, 200, 400, 300)];
  ok.tick(2);
  check(ok.lines.length === 1 && ok.lines[0].startsWith("I 2 "), "preflight granted: captures");
}
// Too big to send: skipped, not switched off.
{
  const e = makeEnv({ hugeJpeg: true });
  e.raw = [win(1, 10, 100, 100, 400, 300), win(2, 20, 300, 200, 400, 300)];
  for (let i = 0; i < 20; i++) { clock += 250; e.tick(2 * i); }
  check(e.lines.length === 0 && e.captures.length >= 2, "too big: nothing sent, still trying");
}

if (failures) { console.error(failures + " check(s) failed"); process.exit(1); }
console.log("PASS: covered-windows reporter extension parses in the reporter and behaves under stubs");
