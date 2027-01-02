"use strict";
// VinylClean Studio — tests of the page's own decisions, without a browser.
//   node studio/tests/test_page.js
const fs = require("fs"), path = require("path"), vm = require("vm");
const dir = path.join(__dirname, "..", "page"), read = f => fs.readFileSync(path.join(dir, f), "utf8");
let fail = 0;
const check = (ok, what) => { console.log(`  [${ok ? " OK " : "FAIL"}] ${what}`); if (!ok) ++fail; };

// The page, with a document that accepts everything and its start left out.
const any = () => new Proxy(function () {}, {get: (o, k) => k === Symbol.toPrimitive ? () => 0 : k === Symbol.iterator ? undefined : k in o ? o[k] : any(), set: (o, k, v) => { o[k] = v; return true; }, apply: () => any(), construct: () => any()});
const app = read("app.js").replace(/^boot\(\).*$/m, "");
const box = {document: any(), window: {}, location: {search: "?k=x"}, navigator: {language: "fr"}, URLSearchParams, console, setTimeout: () => 0, clearTimeout() {}, requestAnimationFrame() {}, cancelAnimationFrame() {}, addEventListener() {}, innerWidth: 1400, innerHeight: 900};
const P = vm.runInNewContext(read("text.js").replace('"use strict";', "") + app.replace('"use strict";', "") +
  ";({TEXT, chosenByEar, judge, apart, reasons, commit, jump, analysis, analysed, scopeOf, scopeName, hist: () => hist, doc: d => { if (d) { doc = d; face = d.faces[0]; hist = [{label: '', doc: snap(), at: 0}]; hi = 0; } return doc; }, lang: l => { lang = l; }, sync: f => { sync = f; }, noUi: () => { ui = () => {}; buildReps = () => {}; draw.all = draw.over = draw.fetch = () => {}; }})", box);

console.log("1. Texts");
const en = Object.keys(P.TEXT.en), fr = Object.keys(P.TEXT.fr), holes = s => [...new Set(s.match(/\{\d\}/g) || [])].sort().join();
check(en.length === fr.length && en.every(k => k in P.TEXT.fr), "Every text exists in both languages");
check(en.every(k => holes(P.TEXT.en[k]) === holes(P.TEXT.fr[k])), "The same values are written in both");
const used = [...app.matchAll(/\bt\("([\w.]+)"[,)]/g)].map(m => m[1]);
check(used.length > 200 && used.every(k => k in P.TEXT.en), "No text is missing: " + used.filter(k => !(k in P.TEXT.en)).join());

console.log("2. Strength chosen by the votes");
const V = l => Object.fromEntries(l.map((v, i) => [i, v]));
check(P.chosenByEar(V([{2: "clicks", 3: "ok", 4: "hurt"}, {2: "clicks", 3: "ok", 4: "ok"}, {3: "ok", 4: "hurt"}]), 5).best === 3, "The one found perfect");
check(P.chosenByEar(V([{2: "clicks", 4: "hurt"}, {2: "clicks", 4: "hurt"}]), 4).best === 2, "A click left is better than music damaged");
check(P.chosenByEar(V([{3: "ok", 5: "ok"}, {3: "ok"}, {3: "ok"}, {3: "clicks"}]), 3).best === 3, "A strength judged only once does not win against one judged four times");
check(P.chosenByEar(V([{2: "ok", 3: "ok", 4: "ok"}]), 4).best === 4 && P.chosenByEar(V([{2: "ok", 3: "ok"}]), 4).best === 3, "As good as each other: the nearest to the advice");
check(P.chosenByEar({}, 3).best === 0 && P.chosenByEar({}, 3).judged === 0, "No vote: no choice");

console.log("3. Analysis kept with the project, out of the history");
P.lang("en"); P.sync(async () => {}); P.noUi();
const ex = [...Array(12)].map((_, i) => ({face: "f1", a: 1000 * i, b: 1000 * i + 600, kind: i % 3, third: 0, w: 1, at: [1, 2, 3, 4, 5].map(s => [9 * s, s === 3 && i % 3 === 2 ? 12 : 9 - s])}));
const five = f => [1, 2, 3, 4, 5].map(s => [f(s), f(s) * .9, f(s) * 1.1]);
const R = {v: 1, sides: [{id: "f1"}], strength: 3, protect: 1, confidence: 1, risk: [0, 0, 0, 1, 2], cost: [0, -.6, -1.2, -.5, .4], clicks: five(s => 40 * s), crackles: five(s => 90 * s), changed: five(() => .001), harm: five(s => s > 3 ? s : 0), ex, judge: ex.slice(0, 10).map((_, i) => ({i, random: i > 6}))};
const face = {id: "f1", letter: "A", trim: {a: 0, b: 100}, layers: [], src: {rate: 100, frames: 12000, ch: 2}};
P.doc({v: 1, name: "x", faces: [face], album: {procAuto: false}, out: {}});
P.analysed(R);
check(P.hist().length === 1 && P.analysis() && !P.hist()[0].doc.includes("judge"), "The analysis is not a step of the history");
P.commit("one", () => { P.doc().name = "y"; });
P.doc().analysis.votes[0] = {3: "ok"};
P.jump(0);
check(P.doc().name === "x" && P.analysis() && P.doc().analysis.votes[0][3] === "ok", "Undo leaves the analysis and the votes alone");
check(P.hist().length === 2, "Two steps only");
P.doc().analysis.blind = true;
const o = [...Array(10)].map((_, i) => P.judge.order(i));
check(o.every(x => [...x].sort().join() === "1,2,3,4,5") && new Set(o.map(x => x.join())).size > 4 && P.judge.order(3).join() === o[3].join(), "Blind: the five strengths, in another order for each excerpt, always the same one");
P.doc().analysis.blind = false;
check(P.judge.order(3).join() === "1,2,3,4,5", "Not blind: in order");
check(P.apart(ex[0]).join() === "1,2" && P.apart(ex[2]).join() === "2,3", "Neighbouring strengths that differ the most");
const why = P.reasons(P.doc().analysis).join(" ");
check(!/\{\d\}|undefined|NaN|why\./.test(why) && /Strength 2 /.test(why) && /What 4 /.test(why), "The advice is explained: " + why);
P.doc().analysis.cost[3] = -1.1;
check(/Strength 4 comes out almost as good/.test(P.reasons(P.doc().analysis).join(" ")), "Another strength almost as good: said");
P.doc().analysis.votes = {0: {3: "ok"}};
P.judge.on = true; P.judge.nodes = []; P.judge.now = () => 0;
P.analysed({...R}, "all");
check(P.judge.on === false && P.doc().analysis.votes[0][3] === "ok", "Analysed again: the sound stops, the votes of the same excerpts stay");
P.analysed({...R, judge: R.judge.slice(1)}, "all");
check(!Object.keys(P.doc().analysis.votes).length, "Other excerpts: new votes");
P.doc().faces.push({...face, id: "f2", letter: "B"});
check(P.scopeOf(P.analysis()) === "all" && P.scopeName(P.analysis()) === "Side A", "A side added since: what was analysed is still said");
P.doc().faces = [];
check(P.analysis() === null, "A side taken away: its analysis is no longer shown");
console.log(fail ? fail + " failed" : "All passed");
process.exit(fail ? 1 : 0);
