# Arenas

There's no `malloc` in richc, and you won't miss it.

`malloc` wants you to look after every little allocation, and to `free` each one exactly once, at exactly the right moment. Who needs the stress?

An arena is a big block of memory which you fill up from the front. Allocating just moves a marker along. When you're finished, you throw the whole lot away in one go.

![Each allocation goes straight after the last, and moves top along](images/arena-bump.svg)

```c
rc_arena arena = rc_arena_make_default();

rc_span_f32 heights = rc_span_f32_make(1000, &arena);
rc_mstr name = rc_mstr_from_cstr("Ben Nevis", 0, &arena);

// ...do something with them...

rc_arena_release(&arena);   // and they're both gone
```

## Why they're so cheap

`malloc` has a tough job. You can free anything, in any order, so it has to keep track of every single block. It finds a gap that fits, maybe splits it, and writes down how big it was. When you `free` it, it has to stitch the gap back together again. And it has to do all that safely for every thread.

![A malloc heap has a header for each block and gaps between them, while an arena has neither](images/arena-malloc.svg)

An arena does almost none of that. This is pretty much all there is to an allocation:

```c
size = (size + 15) & ~15u;                // keep everything aligned

if (size > arena->end - arena->top) {
    make_room(arena, size);               // hardly ever happens
}

void *result = chunk_address(arena) + arena->top;

arena->top += size;
```

There's no searching, no locking, and no header on each block. Things you allocate together also end up next to each other, which your cache will thank you for.

Freeing is even better. Resetting an arena takes the same time whether there are ten things in it or ten million!

In a quick test on Linux, with 10,000 small allocations all freed together, an arena was about ten times faster than `malloc` and `free`. So you don't need to avoid allocating. Just do it.

## Think about lifetimes

Don't worry about when each *thing* should be freed. Instead, ask which things can all be freed *together*. Most programs only have a few answers to that.

![An app arena lasts throughout, a level arena for one level, and a frame arena is reset every frame](images/arena-lifetimes.svg)

So you need an arena per lifetime, not an arena per thing. Here's a typical game:

```c
rc_arena level = rc_arena_make_default();
rc_arena frame = rc_arena_make_default();

load_level(&world, &level);

while (is_playing(&world)) {
    rc_arena_reset(&frame);
    draw_frame(&world, &frame);
}

rc_arena_release(&frame);
rc_arena_release(&level);
```

`rc_arena_reset` empties an arena but hangs on to its memory, so the next frame can fill it again without asking anyone for more.

## Passing them around

If a function gives you something back, you choose where it lives. Pass the arena by pointer, as the last argument:

```c
rc_array_f32 peaks = rc_array_f32_make(100, &level);

rc_array_f32_push(&peaks, 1345.0f, &level);
```

Notice that `push` wants the arena too. The array doesn't remember where it came from, because nothing in richc keeps a pointer to your arena. It's a little more typing, but you can always see what allocates, and how long it'll last.

## Scratch arenas

This is the good bit!

Often a function needs some memory just while it's working. So pass it an arena *by value*. It gets its own copy of the marker, and can allocate whatever it likes. When it returns, the copy disappears, and yours never moved.

![Inside the call, scratch.top moves along while arena.top stays put](images/arena-scratch.svg)

```c
float median(rc_view_f32 values, rc_arena scratch)
{
    rc_array_f32 sorted = rc_array_f32_from_view(values, 0, &scratch);

    sort_floats(sorted.span);
    return rc_array_f32_get(&sorted, sorted.num / 2);
}
```

No clean-up, no leaks, and it only costs a 16 byte copy.

Some functions take both: an arena for the result, and another for their workings.

```c
rc_rect_pack_result packed = rc_rect_pack(sizes, atlas_size, 1, &level, frame);
```

There's one golden rule here: **never pass the same arena as both**. They'd start from the same place, and scribble all over each other. richc's own functions assert if you try it.

## Growing things

If there's room after it, the last allocation in an arena can grow right where it is. Anything else has to be copied to the end, leaving a hole behind.

![The last allocation grows in place, while an earlier one is copied to the end](images/arena-grow.svg)

What if the last allocation grows past the end of its chunk? (A chunk is a block of memory the arena has got hold of. There's more on those [below](#the-arena).) The arena first tries to make the chunk itself bigger, using the pages straight after it. If that works, nothing has to move.

If something else is already using those pages, your allocation is copied to another chunk with enough room, and the old space is wasted. Either way, `rc_arena_realloc` gives you back the right pointer, so always use that one.

![A chunk grows if the pages after it are free, and otherwise the allocation is copied to another chunk](images/arena-grow-chunk.svg)

You don't get wasted space back until the arena is reset or released. So if you're filling an array, give it a sensible capacity up front.

There *is* an `rc_arena_free`, but it only works on the last allocation. For anything else, it shrugs and returns `false`.

## Rewinding

You can also take a bookmark, and go back to it later. It's handy when something fails halfway through:

```c
rc_arena_mark mark = rc_arena_save(&level);

if (!load_monsters(&world, &level)) {
    rc_arena_restore(&level, mark);   // what monsters?
}
```

## Arenas and threads

Can two threads allocate from two different arenas at the same time? Yes! And they won't slow each other down.

![Threads with an arena each only meet at the page heap, while threads sharing one take its lock every time](images/arena-threads.svg)

An `rc_arena` has no lock, because it belongs to one thread at a time. Allocating only touches that arena and its own memory, so there's nothing to fight over.

The one thing arenas do share is the *page heap*, where their memory comes from. That does have a lock, but an arena only takes it when it's made, when it's released, or when it needs more memory.

With the default settings, that's roughly once for every 64 KiB you allocate. Once an arena has grown big enough and you're just resetting it, it's never. If a thread is going to need a lot, ask for bigger chunks, and it'll visit even less:

```c
rc_arena big = rc_arena_make(1024 * 1024);   // 1 MiB at a time
```

What you *can't* do is use the same `rc_arena` from two threads at once. They could both be given the same memory, and nothing will stop them. Handing an arena over to another thread is fine, as long as it goes through a lock or a join.

### Sharing one with rc_arena_ts

Sometimes several threads need to put their results in one place, which outlives all of them. That's what `rc_arena_ts` is for. It's a normal arena with a mutex next to it:

```c
typedef struct rc_arena_ts {
    rc_mutex lock_;
    rc_arena arena_;
} rc_arena_ts;
```

It has the same calls as a normal arena. Each one takes the lock, does the normal thing, and lets go again. Zeroing happens after the lock is released, so a big `rc_arena_ts_alloc_zero` doesn't hold everybody up.

If you've got a few things to allocate, or you're calling something which wants an `rc_arena`, lock it once and use the arena inside:

```c
rc_arena *arena = rc_arena_ts_lock(&results);
rc_span_f32 heights = rc_span_f32_make(1000, arena);
rc_mstr name = rc_mstr_from_cstr("Ben Nevis", 0, arena);

rc_arena_ts_unlock(&results);
```

It differs from a normal arena in a few ways:

- **Every allocation takes the lock.** That's quick if nobody else has it, but busy threads will end up queueing.
- **You can't save and restore.** You'd be throwing away other threads' allocations too.
- **Growing in place is less likely.** It only works if no other thread has allocated anything since.
- **Never copy one.** The copy would have its own lock, which protects nothing. So it can't be a scratch arena.
- **Only reset or release it when no other thread is using it.**

The best way to use one is as little as possible. Let each thread work in its own arena, and just copy the finished result into the shared one.

## How it's implemented

### The arena

An arena is just four numbers, describing a position in a chain of *chunks*:

```c
typedef struct rc_arena {
    uint32_t first;   // page number of the first chunk
    uint32_t chunk;   // page number of the current chunk
    uint32_t top;     // offset of the next free byte in the current chunk
    uint32_t end;     // size of the current chunk, in bytes
} rc_arena;
```

![first and chunk pick out chunks in the chain, and top and end are offsets in the current chunk](images/arena-chunks.svg)

A chunk is a run of 64 KiB pages. The chain is a linked list, and each chunk starts with a 16 byte header:

```c
typedef struct rc_chunk_header {
    uint32_t sentinel;    // a magic number
    uint32_t next;        // page number of the next chunk, or 0
    uint32_t pages;       // how big this chunk is
    uint32_t min_pages;   // how much to grow by (first chunk only)
} rc_chunk_header;
```

Links are page numbers, not pointers. They're half the size, and page 0 is never used, so 0 can mean "none". That's also why a zeroed `rc_arena` is one which hasn't been made yet.

Chunks sit right next to each other, so if you run off the end of one, you'll probably hit the next one's sentinel. Debug builds check it every time they read a header.

When the current chunk is full, the arena tries these in turn:

1. Move into the next chunk in the chain, if there's one with enough room. This doesn't need the lock.
2. Make the current chunk bigger, if the pages after it are free.
3. Get a new chunk, big enough for whatever you asked for, and link it in after the current one.

So arenas don't have a fixed size, and your allocations never move unless you resize them.

This is also why scratch arenas work so well. If the copy adds a chunk, the link is in the chunk's header, not in the copy. The original arena will find it there and use it later.

### The page heap

The page heap is one continuous range of addresses, divided into pages. Inside, it's mostly three things: the address of page 0, the *top*, and a free list. Every page below the top belongs to either an arena or the free list.

![The free list links runs of free pages through headers in the pages themselves](images/arena-page-heap.svg)

So yes, there's a free list, but it holds runs of pages instead of individual allocations. It's a singly linked list in address order. Each free run has its header in its own first page, so the list doesn't need any extra memory.

- **Taking pages** uses the smallest free run that's big enough. They're cut from the front of it, so the new chunk has free pages right after it to grow into. If nothing fits, the top moves up.
- **Releasing pages** puts them in the list, and merges them with any free neighbours. If they reach the top of the heap, the top comes back down instead.

Searching the list means walking along it. But merging keeps it short, and arenas only come here for whole chunks, so it hardly ever matters.

Every arena takes at least one page. A handful of arenas is great; ten thousand, not so much.

### Native and wasm

The API is the same everywhere. The only real difference is where the page heap gets its pages.

![Native reserves addresses and puts memory behind them as needed, while wasm grows its linear memory](images/arena-platforms.svg)

| | Native | wasm |
|---|---|---|
| **The page heap is** | 64 GiB of reserved addresses (1 GiB on 32-bit) | linear memory, after your globals and stack |
| **More pages come from** | the OS, by committing them | `memory.grow` |
| **Free pages** | up to 16 MiB kept for reuse, and the rest go back to the OS | all kept for reuse, as wasm memory can't shrink |
| **Touching pages which were given back** | crashes, so you'll know about it | isn't caught |
| **You run out at** | 64 GiB, or when the OS says no | 4 GiB, or 1 GiB with threads (see `RICHC_WASM_MAX_MEMORY`) |

On wasm, nothing else may call `memory.grow`. richc expects its pages to be in one continuous run, and panics if they aren't.

## Odds and ends

- **Memory isn't zeroed.** You get whatever was there before. Use the `_zero` versions if you care.
- **You never get `NULL`.** If memory runs out, richc calls your handler, if you set one, and then panics.
- **Used something after it was freed?** Build with AddressSanitizer. It knows about arenas, and will tell you exactly where you did it.

## API summary

### Making and releasing

| Call | What it does |
|---|---|
| `rc_arena_make_default()` | Makes an arena with 64 KiB chunks |
| `rc_arena_make(chunk_size)` | Makes an arena with chunks of at least `chunk_size` bytes |
| `rc_arena_release(&a)` | Gives all its memory back to the page heap |
| `rc_arena_is_same(&a, &b)` | True if two arenas share the same chunks |

### Allocating

| Call | What it does |
|---|---|
| `rc_arena_alloc(&a, size)` | Allocates `size` bytes, aligned to 16 |
| `rc_arena_alloc_zero(&a, size)` | Same, but zeroed |
| `rc_arena_alloc_aligned(&a, size, align)` | Same as `alloc`, but aligned to any power of two up to 64 KiB |
| `rc_arena_realloc(&a, ptr, old_size, new_size)` | Resizes an allocation, in place if possible |
| `rc_arena_realloc_zero(&a, ptr, old_size, new_size)` | Same, but any extra bytes are zeroed |

### Freeing

| Call | What it does |
|---|---|
| `rc_arena_reset(&a)` | Frees everything, but keeps the chunks |
| `rc_arena_save(&a)` | Returns a mark for the current position |
| `rc_arena_restore(&a, mark)` | Frees everything allocated since the mark |
| `rc_arena_free(&a, ptr, size)` | Frees the last allocation. Returns `false` if it wasn't the last |

### Sharing between threads

`rc_arena_ts` has its own versions of everything above, apart from `is_same`, `save` and `restore`. It also has:

| Call | What it does |
|---|---|
| `rc_arena_ts_lock(&a)` | Locks it, and returns the `rc_arena` inside |
| `rc_arena_ts_unlock(&a)` | Unlocks it again |

### The page heap

| Call | What it does |
|---|---|
| `rc_arena_init()` | Sets up the page heap. Making an arena does this for you |
| `rc_arena_deinit()` | Tears it down, along with every arena |
| `rc_arena_set_oom_handler(fn)` | Sets what to call when memory runs out |
