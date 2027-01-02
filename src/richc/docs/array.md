# Views, spans and arrays

Pass a C array to a function, and it forgets how long it is. So you pass the length as well, and hope that everybody keeps the two together.

richc keeps them together for you. There are three types for the job:

- A **view** is some elements you can look at.
- A **span** is some elements you can change.
- An **array** is some elements you can change, and add more to.

![An array, a span and a view, all pointing at the same elements in an arena](images/array-three.svg)

```c
rc_array_f32 heights = rc_array_f32_make(100, &level);

rc_array_f32_push(&heights, 1345.0f, &level);   // Ben Nevis
rc_array_f32_push(&heights, 1085.0f, &level);   // Snowdon
rc_array_f32_push(&heights, 978.0f, &level);    // Scafell Pike

float tallest = highest(heights.view);
```

Every element type has its own three. There are ready-made ones for numbers, strings and vectors, in headers like `richc/array/f32.h`, and it only takes a couple of lines to make them for your own structs. See [templates.md](templates.md) for how that works. We'll use `f32` here, and a `monster` or two.

## Why three?

Because then you can see what a function is going to do to your data, just from its arguments:

```c
float highest(rc_view_f32 heights);                      // only looks
void raise_all(rc_span_f32 heights, float by);           // changes them
void add_hills(rc_array_f32 *heights, rc_arena *arena);  // adds some more
```

The rule is to ask for the least you can get away with:

| You want to | Use |
|---|---|
| Read some elements | `rc_view_f32` |
| Change them, but not how many there are | `rc_span_f32` |
| Add or remove elements | `rc_array_f32 *` |

It works for structs too. If a struct is just handing over its results, give it a view, even if they were built in an array.

Views and spans are only a pointer and a count, so pass them by value. An array goes by pointer, as adding to it changes the array itself as well as what's in it.

## Getting from one to another

An array already has a span and a view inside it. A span has a view. You just ask for them:

```c
raise_all(heights.span, 10.0f);
float tallest = highest(heights.view);
```

There's no conversion going on. They're [the same bytes](#sharing-the-same-bytes), with another name.

You can't go the other way. A view won't turn back into a span, and a span won't turn into an array, because whoever gave it to you didn't say you could do that. If you need to, make a copy:

```c
rc_array_f32 mine = rc_array_f32_from_view(heights.view, 0, &level);
```

The `0` is the smallest capacity you'll accept. Make it bigger if you're about to add things.

Watch out for plain old `=`, though. That copies the pointer and the count, but not the elements, so now there are two arrays sharing the same memory. That's what you want for a view, but hardly ever for an array. Use `rc_array_f32_make_copy` instead.

## Making them

**If you know how many you want**, make a span, and then fill it in:

```c
rc_span_f32 squares = rc_span_f32_make(100, &level);

for (uint32_t i = 0; i < squares.num; i++) {
    rc_span_f32_set(squares, i, (float)(i * i));
}
```

**If you don't**, make an array. Give it enough room for a normal day, and it'll look after itself if things get out of hand:

```c
rc_array_f32 found = rc_array_f32_make(64, &level);
```

Or start with nothing at all. A zeroed array is an empty one, and it'll get some memory the first time you push to it:

```c
rc_array_f32 found = {0};
```

**If you've already got a C array**, wrap it up. This doesn't copy anything:

```c
static const float defaults[] = {1.0f, 2.5f, 4.0f};
rc_view_f32 view = RC_VIEW(defaults);
```

There's an `RC_SPAN` too. These only work in a declaration, and only with a real array, as they use `sizeof` to count it. Anywhere else, use `rc_view_f32_from_ptr(data, num)`.

None of them own any memory. It all belongs to the arena, so there's nothing to clean up. Arrays don't remember which arena that was, either, so you pass it every time you add something. [arena.md](arena.md) has more about that.

## Getting at the elements

There are three ways, and they work the same for all of them:

```c
float height = rc_view_f32_get(view, i);       // read it
rc_span_f32_set(span, i, height + 1.0f);       // write it
rc_array_monster_at(&monsters, i)->health--;   // change part of it
```

`at` gives you a pointer, which is good for poking at one field of a big struct. For a view it's a `const` pointer, and there isn't a `set`.

Why not just write `view.data[i]`? You could, but then nobody's checking. In a debug build, these all stop the program on the spot if `i` is out of range.

In a release build the checks are gone, and so is everything else. We tried adding up a view of integers, and doing the same with a raw pointer, and both clang and gcc made exactly the same instructions for each. So there's no excuse!

## Taking a part of one

You can slice a view or a span however you like, and you get another one back:

![first, last, drop_first, drop_last and subview each pick out a run of the original elements](images/array-slices.svg)

```c
rc_view_f32 podium = rc_view_f32_first(heights.view, 3);
rc_view_f32 others = rc_view_f32_drop_first(heights.view, 3);
```

Spans have exactly the same ones, except it's `subspan` instead of `subview`. To slice an array, slice its `.span` or its `.view`.

It's still the same memory, so there's no copying, and if you change an element through one span, you'll see it in the others. They can't go wrong, either. If you ask for more than there is, you get as much as there is.

## Growing

This is what arrays are for. Mostly you'll be using `push`:

```c
uint32_t boss = rc_array_monster_push(&monsters, (monster) {.health = 500}, &level);
```

You can also `append` a whole view, `insert` in the middle, or use `push_n` to add several and fill them in yourself.

When an array runs out of room, it doubles its capacity. So it grows less and less often: pushing a thousand elements, one at a time, only makes it grow 8 times. If you've asked for a size in particular, with `make`, `reserve` or `resize`, you get exactly that.

If it's the last thing in its arena, it can usually grow right where it is. If not, [it has to move](arena.md#growing-things), and it leaves a hole behind. So if you've got a rough idea of how big it'll be, say so up front.

### Use indices, not pointers

See that `push` gave us an index? Hang on to that, and not a pointer:

```c
rc_array_monster_push(&monsters, (monster) {.health = 10}, &level);
rc_array_monster_at(&monsters, boss)->health -= 50;
```

Here's what goes wrong if you don't:

```c
monster *boss = rc_array_monster_at(&monsters, 0);

rc_array_monster_push(&monsters, (monster) {.health = 10}, &level);
boss->health -= 50;   // who are we hitting?
```

![After an array moves, the pointer is left behind in the old memory, but the index still finds the element](images/array-index.svg)

If that push made the array move, `boss` is pointing at where it used to be. The nasty thing is that it probably won't crash. The arena still has the old memory, so you'll be fighting a ghost. AddressSanitizer will catch it, though.

Views and spans have a pointer inside them, so the same goes for those. Get a fresh `.view` once you've finished adding things.

Indices are also half the size of a pointer on a 64-bit machine, and they still make sense if you save them in a file. When there's no answer to give, richc uses `RC_INDEX_NONE`. Just remember that inserting or removing will shuffle along everything after it.

## Strings

Strings are the same idea, with their own names:

| | Elements | Text |
|---|---|---|
| **Look at it** | `rc_view_f32` | `rc_str` |
| **Change it** | `rc_span_f32` | (there isn't one) |
| **Add to it** | `rc_array_f32` | `rc_mstr` |

An `rc_mstr` has a `.view` which is an `rc_str`, just like an array does. But they aren't made from the array template. They count with `len` instead of `num`, they have functions which are more use for text, and an `rc_mstr` always has a null after it, in case some C function wants one.

If you want the raw bytes, `richc/bytes.h` has an array of those, and can turn them into strings:

```c
rc_str text = rc_view_bytes_as_str(bytes.view);             // no copying
rc_mstr owned = rc_array_bytes_to_mstr(&bytes, &level);     // takes over the memory
```

And for an array *of* strings, there's `richc/array/str.h`.

## What does it cost?

Hardly anything:

- **Passing a view or a span** is the same as passing a pointer and a count. On 64-bit Linux, they go in two registers.
- **Reading and writing elements** is free, as we've seen.
- **Slicing** is a comparison or two, and a bit of adding up.
- **Pushing** checks there's room, and then writes the element.
- **Inserting and removing** have to move everything after them, so they're slow near the start of a big array.

In a quick test on Linux, pushing a million integers took about half a millisecond, even if the array started with nothing. With something else always in the way, so that it had to move each time it grew, it still took under a millisecond.

But filling a span of a million was over five times faster than pushing them! There's no need to check for room, so the compiler can write several at once. If you know how many there are, tell it.

## Threads

Any number of threads can read the same elements at once. They can write at the same time too, as long as they're not touching the same ones, so you can split up a big job by giving each thread its own piece:

```c
uint32_t half = heights.num / 2;
rc_span_f32 mine = rc_span_f32_first(heights.span, half);
rc_span_f32 yours = rc_span_f32_drop_first(heights.span, half);
```

What you can't do is add to an array while anyone else is using it. There's no lock, and it might move.

## How it's implemented

### Sharing the same bytes

A view is a pointer and a count. A span is the same, but without the `const`. An array is a span, with a capacity on the end:

```c
typedef struct rc_view_f32 {
    const float *data;
    uint32_t num;
} rc_view_f32;

typedef struct rc_span_f32 {
    union {
        rc_view_f32 view;
        struct {
            float *data;
            uint32_t num;
        };
    };
} rc_span_f32;

typedef struct rc_array_f32 {
    union {
        rc_span_f32 span;
        rc_view_f32 view;
        struct {
            float *data;
            uint32_t num;
        };
    };
    uint32_t cap;
} rc_array_f32;
```

![Byte by byte, data and num are in the same place in all three, and cap comes after them in an array](images/array-overlay.svg)

The unions put `data` and `num` in the same place in all three. So `heights.num`, `heights.span.num` and `heights.view.num` aren't just equal, they're the same four bytes. They can never get out of step, because there's nothing to keep in step.

Since the struct inside each union has no name, you can write `heights.data` without having to go through anything.

It costs a bit of padding. An array is 24 bytes on a 64-bit machine, 8 of which aren't used. On wasm, where pointers are smaller, there isn't any: a view or a span is 8 bytes, and an array is 12.

### Making room

Everything which adds elements comes through here first:

```c
if (array->num + n <= array->cap) {
    return;
}

rc_array_f32_reserve(array, rc_array_f32_grown_capacity_(array->cap, array->num + n), arena);
```

The new capacity is the biggest of these:

- double the old one
- however many you need
- 8, so that little arrays don't start with a flurry of growing

Then `reserve` asks the arena to resize the memory. That's an `rc_arena_realloc`, and it's the arena which decides if it has to move.

If you don't need to grow, the arena isn't touched at all. So if you're sure there's room, you can pass `NULL` for it.

Counts are 32-bit, and so is the size in bytes, so an array can hold just under 4 GiB. If you ask for more than that, richc panics, even in a release build. Otherwise the sum would wrap around, and you'd get a tiny buffer and a big surprise.

### Rotating

`rc_span_f32_rotate(span, k)` moves the first `k` elements to the end, and it doesn't need any extra memory to do it. There's a nice trick to that. Call the first `k` elements one block, and the rest another. Swap the smaller block with the same number of elements from the bigger one, right next to it. Now those ones are where they should be. Then do the same again with whatever's left:

![Rotating eight elements by three takes four rounds of swapping, with more of them in their final place after each](images/array-rotate.svg)

Each round goes straight through memory, which the cache likes, and it never takes more than `num - 1` swaps in all.

## Odds and ends

- **New elements aren't zeroed,** unless you use one of the `_zero` versions.
- **`const` doesn't go very deep.** You can still get a span from a `const rc_array_f32 *`, and change the elements. If you don't want them changed, pass a view.
- **Don't append an array to itself** without reserving the room first. If it moves, the view you passed is left behind.
- **Everything is aligned to 16 bytes,** as that's what the arena gives you. An element type which needs more than that won't compile.
- **`release` is rarely worth it.** It only gives the memory back if the array was the last thing in its arena. Usually you'll just reset the arena.
- **`rc_view_u8` and `rc_view_bytes` are different types,** even though they're both bytes.

## API summary

These are the `f32` ones. `v` is a view, `s` is a span, and `a` is an array.

### Making and releasing

| Call | What it does |
|---|---|
| `rc_span_f32_make(num, &arena)` | Makes a span of `num` elements |
| `rc_span_f32_make_zero(num, &arena)` | Same, but zeroed |
| `rc_array_f32_make(capacity, &arena)` | Makes an empty array with room for `capacity` |
| `rc_array_f32_from_view(v, min_capacity, &arena)` | Makes an array with a copy of a view in it |
| `rc_array_f32_make_copy(&a, min_capacity, &arena)` | Makes a copy of an array |
| `rc_view_f32_from_ptr(data, num)` | Wraps a pointer and a count. There's one for spans too |
| `RC_VIEW(c_array)`, `RC_SPAN(c_array)` | Wraps a C array, when declaring a view or a span |
| `rc_array_f32_release(&a, &arena)` | Zeroes the array, and frees its memory if it was the last thing in the arena |

### Getting at elements

Views, spans and arrays all have these, except that a view doesn't have `set`. An array goes in as `&a`.

| Call | What it does |
|---|---|
| `rc_view_f32_get(v, i)` | Returns element `i` |
| `rc_span_f32_set(s, i, value)` | Changes element `i` |
| `rc_view_f32_at(v, i)` | Returns a pointer to element `i` |
| `rc_view_f32_last_at(v)` | Returns a pointer to the last element |
| `rc_view_f32_is_empty(v)` | True if it has no elements |
| `rc_view_f32_is_valid(v)` | True if it points at anything |

There's also `RC_AT(x, i)`, which works on any of them. It checks the index, but not the type, so richc doesn't use it itself.

### Taking a part

These are for views and spans.

| Call | What it does |
|---|---|
| `rc_view_f32_first(v, n)` | The first `n` elements |
| `rc_view_f32_last(v, n)` | The last `n` |
| `rc_view_f32_drop_first(v, n)` | All but the first `n` |
| `rc_view_f32_drop_last(v, n)` | All but the last `n` |
| `rc_view_f32_subview(v, start, end)` | From `start` up to, but not including, `end`. For a span, it's `subspan` |

### Rearranging

| Call | What it does |
|---|---|
| `rc_span_f32_reverse(s)` | Reverses the elements |
| `rc_span_f32_rotate(s, k)` | Moves the first `k` elements to the end |

For sorting and searching, see [templates.md](templates.md#searching-and-sorting).

### Adding

| Call | What it does |
|---|---|
| `rc_array_f32_push(&a, value, &arena)` | Adds an element to the end, and returns its index |
| `rc_array_f32_push_n(&a, n, &arena)` | Adds `n` elements, and returns the index of the first |
| `rc_array_f32_append(&a, v, &arena)` | Adds a copy of a view, and returns the index of its first element |
| `rc_array_f32_insert(&a, i, value, &arena)` | Inserts an element at `i`, and moves the rest up |
| `rc_array_f32_insert_n(&a, i, n, &arena)` | Inserts `n` elements at `i` |

`push_n` and `insert_n` have `_zero` versions too.

### Removing

| Call | What it does |
|---|---|
| `rc_array_f32_pop(&a)` | Removes the last element, and returns it |
| `rc_array_f32_pop_n(&a, n)` | Removes the last `n` |
| `rc_array_f32_remove(&a, i)` | Removes element `i`, and moves the rest down |
| `rc_array_f32_remove_n(&a, i, n)` | Removes `n` elements from `i` |
| `rc_array_f32_reset(&a)` | Removes everything, but keeps the memory |

### Changing the size

| Call | What it does |
|---|---|
| `rc_array_f32_reserve(&a, capacity, &arena)` | Makes sure there's room for `capacity`. It never shrinks |
| `rc_array_f32_resize(&a, num, &arena)` | Changes how many elements there are, and returns a span of them all |
| `rc_array_f32_resize_zero(&a, num, &arena)` | Same, but any new ones are zeroed |
