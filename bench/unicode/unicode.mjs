// Node's side of the Unicode comparison with Luwu and Python. compare.luwu runs it with the path of samples.txt.
// JavaScript has no casefolding or encoding detection, and Turkish case mapping goes through toLocaleLowerCase.
import { readFileSync } from "node:fs";

const samples = readFileSync(process.argv[2], "utf8").split("\n");
if (samples.at(-1) === "") samples.pop();

const segmenter = new Intl.Segmenter("en", { granularity: "grapheme" });
const hex = (s) => Buffer.from(s, "utf8").toString("hex").toUpperCase();

const operations = [
    ["lower", (s) => s.toLowerCase()],
    ["upper", (s) => s.toUpperCase()],
    ["lower_tr", (s) => s.toLocaleLowerCase("tr")],
    ["upper_tr", (s) => s.toLocaleUpperCase("tr")],
    ["nfc", (s) => s.normalize("NFC")],
    ["nfd", (s) => s.normalize("NFD")],
    ["nfkc", (s) => s.normalize("NFKC")],
    ["nfkd", (s) => s.normalize("NFKD")],
    ["graphemes", (s) => String([...segmenter.segment(s)].length)],
    ["utf16le", (s) => Buffer.from(s, "utf16le")],
];

for (const [name, run] of operations) {
    samples.forEach((sample, i) => {
        const result = run(sample);
        let text;
        if (name === "graphemes") text = result;
        else if (Buffer.isBuffer(result)) text = result.toString("hex").toUpperCase();
        else text = hex(result);
        console.log(`result\t${name}\t${i + 1}\t${text}`);
    });
}

const joined = samples.join("\n");
const mixed = joined.repeat(Math.ceil(1e6 / Buffer.byteLength(joined)));
const ascii = (samples[0] + "\n").repeat(Math.ceil(1e6 / (samples[0].length + 1)));
const nfdMixed = mixed.normalize("NFD");

const timed = [
    ["lower", operations[0][1]],
    ["upper", operations[1][1]],
    ["nfc", operations[4][1]],
    ["nfd", operations[5][1]],
    ["nfc_of_nfd", () => nfdMixed.normalize("NFC")],
    ["graphemes", (s) => { let n = 0; for (const _ of segmenter.segment(s)) n++; return n; }],
    ["utf16le", operations[9][1]],
];

for (const [name, run] of timed) {
    for (const [corpus, text] of [["mixed", mixed], ["ascii", ascii]]) {
        const size = Buffer.byteLength(text);
        let rounds = 0;
        const start = performance.now();
        do {
            run(text);
            rounds++;
        } while (performance.now() - start < 500);
        const seconds = (performance.now() - start) / 1000 / rounds;
        console.log(`time\t${name}\t${corpus}\t${(size / seconds / 1e6).toFixed(1)}`);
    }
}
