# Python's side of the Unicode comparison with Luwu and Node. compare.luwu runs it with the path of samples.txt.
# Python has no grapheme segmentation, Turkish case mapping or encoding detection in its standard library.
import sys
import time
import unicodedata

samples = open(sys.argv[1], encoding="utf-8").read().split("\n")
if samples[-1] == "":
    samples.pop()

operations = [
    ("lower", str.lower),
    ("upper", str.upper),
    ("casefold", str.casefold),
    ("nfc", lambda s: unicodedata.normalize("NFC", s)),
    ("nfd", lambda s: unicodedata.normalize("NFD", s)),
    ("nfkc", lambda s: unicodedata.normalize("NFKC", s)),
    ("nfkd", lambda s: unicodedata.normalize("NFKD", s)),
    ("utf16le", lambda s: s.encode("utf-16-le")),
]

for name, run in operations:
    for index, sample in enumerate(samples, 1):
        result = run(sample)
        data = result if isinstance(result, bytes) else result.encode("utf-8")
        print(f"result\t{name}\t{index}\t{data.hex().upper()}")

joined = "\n".join(samples)
mixed = joined * -(-1000000 // len(joined.encode("utf-8")))
ascii = (samples[0] + "\n") * -(-1000000 // (len(samples[0]) + 1))
nfd_mixed = unicodedata.normalize("NFD", mixed)
operations.insert(7, ("nfc_of_nfd", lambda _: unicodedata.normalize("NFC", nfd_mixed)))

timed = {"lower", "upper", "casefold", "nfc", "nfd", "nfc_of_nfd", "utf16le"}
for name, run in operations:
    if name not in timed:
        continue
    for corpus_name, text in (("mixed", mixed), ("ascii", ascii)):
        size = len(text.encode("utf-8"))
        rounds = 0
        start = time.perf_counter()
        while True:
            run(text)
            rounds += 1
            if time.perf_counter() - start > 0.5:
                break
        seconds = (time.perf_counter() - start) / rounds
        print(f"time\t{name}\t{corpus_name}\t{size / seconds / 1e6:.1f}")
