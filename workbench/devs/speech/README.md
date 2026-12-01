# Speech

The speech stack provides:

- `translator.library` preserves the classic `Translate()` entry point.
- `narrator.device` preserves the classic phoneme and `mouth_rb` interfaces.
- `speech.device` is the versioned UTF-8 text API for new applications.

The redistributable NRL rules and free voice are compiled in. At module load,
the libraries and devices read an optional narrator-ts resource from:

```text
DEVS:Speech/speech.iff
```

Generate a version 1 `FORM NARR` resource with
[narrator-ts](https://github.com/bitplane/narrator-ts):

```sh
npm run export:aros -- -o speech.iff
npm run export:aros -- -o speech.iff \
  --translator data/translator-33.2.json \
  --voice data/narrator-33.2.json
```

Authentic tables are not distributed with AROS.

The same tables are compiled into speechcore as the fallback when that file is
absent. After replacing `speech.iff`, bring them into step with it:

```sh
python3 workbench/libs/speechcore/gen_tables.py workbench/devs/speech/speech.iff
```

It rewrites the arrays in `speech_data.c` and `speech_voice.c` and the counts
in `speech_data.h`; run on the file they came from, it changes nothing.

## `speech.device` v1

Open unit 0 with `struct IOSpeech`, set `ios_APIVersion` to
`SPEECH_API_VERSION`, put UTF-8 text in the standard `io_Data`/`io_Length`
fields, and issue `CMD_WRITE`.

`SDCMD_QUERY` returns the available engine metadata. Engine, voice, style,
language, rate, pitch, volume, and sample frequency are selected through the
`SPEECHA_*` tag list.

The built-in backend is `narrator`, with `male` and `female` voices and
`natural` and `robotic` styles.

Text is read as a person would read it: numbers, money, times, dates, units,
symbols, acronyms and abbreviations become words (`£20` is "twenty pounds",
`3:45pm` "three forty five pee em", `BBC` "bee bee see"), and accented and
other non-ASCII text is folded to what the translator can read. Engines that
do this report `SPEECHCAP_NORMALISE`. Set `SPEECHA_Literal` to `TRUE` for
`translator.library`'s own reading instead, digits one at a time, symbols
dropped and anything outside ASCII refused with `SDERR_UNSUPPORTEDCHAR`.

The rules are narrator-ts's (`narrator-ts/text`), in
`workbench/libs/speechcore/text.c`, and
`developer/debug/test/speech/expand.tsv` is their specification, shared with
narrator-ts. `gen_text_tables.py` regenerates the Unicode folding table.
