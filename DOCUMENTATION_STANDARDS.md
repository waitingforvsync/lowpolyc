# Documentation standards

How richc's documentation is written. It grows as documents are reviewed. The first one is
[arena.md](src/richc/docs/arena.md).

## Where things go

- One document per topic, in `src/richc/docs/`, named after its header.
- Diagrams go in `src/richc/docs/images/`, named after their document: `arena-scratch.svg`.

## Voice

- Write as Rich would: casual, fun and light. An occasional exclamation mark is fine.
- Use British English.
- Don't overdo the Britishness. "Do something with them" is fine; "do something splendid with them"
  isn't. The same goes for "lovely".
- Keep headings plain: "How it's implemented", not "Under the bonnet", and "API summary", not "The
  whole lot".
- Be brief. Nobody likes wading through thick prose.
- Keep paragraphs short.

## Content

- Describe what the code does now. Leave out its history, and what changed.
- Cover how a thing is meant to be used and the thinking behind it, as well as its data and API.
- Show why it's worth using. If it's faster than the usual way, say so, and explain why.
- Say what is thread safe and what isn't, and how that's done without slowing things down.
- Go into real technical detail under "How it's implemented": the structs, the algorithms, and how
  they're laid out in memory.
- End with an API summary, in tables grouped by what the calls are for.
- If something is hard to explain, use a diagram or a snippet.
- Snippets are idiomatic richc. Use spans, arrays and strings, not raw pointers and `sizeof`.
- Every snippet must compile.

## Diagrams

- Draw them as `.svg`, and give each one alt text that says what it shows.
