# Header templates

C doesn't have generics. If you want an array of monsters, and then an array of weapons, you either write it twice, or you start casting things to `void *` and hoping.

richc has a third way. A *header template* is a header which you include once for each type. Define a macro or two to say what you want, and it writes the code for you:

```c
typedef struct monster {
    rc_str name;
    rc_vec3f position;
    uint32_t health;
} monster;

#define RC_ARRAY_TYPE monster
#include "richc/array.template.h"
```

![Each element type you give the array template gets a view, a span and an array of its own](images/template-stamp.svg)

That's all it takes! You've now got an `rc_array_monster`, and functions to go with it:

```c
rc_array_monster monsters = rc_array_monster_make(20, &level);

rc_array_monster_push(&monsters, (monster) {.name = RC_STR("Nessie"), .health = 100}, &level);
```

These are ordinary structs and functions, exactly as if you'd typed them out yourself. So the compiler knows all about them, and if you try to push a weapon, it'll tell you.

(What you can do with an array is in [array.md](array.md). This document is about where it came from.)

## Using one

The macros you define are called *control macros*. They're always named after the template, and they're all listed at the top of its header. The array template has two that matter:

| Macro | What it's for |
|---|---|
| `RC_ARRAY_TYPE` | The element type. You always need this one |
| `RC_ARRAY_NAME` | What to call it, if the type's own name won't do |

The name is what goes on the end of `rc_array_`. By default it's the type, which is fine for a `monster`. But an array of `rc_vec3f` would be an `rc_array_rc_vec3f`, which is a bit of a mouthful, and a type like `unsigned int` isn't a name at all. So give it a better one:

```c
#define RC_ARRAY_TYPE rc_vec3f
#define RC_ARRAY_NAME vec3f
#include "richc/array.template.h"   // rc_array_vec3f
```

You don't need to `#undef` anything. The template clears up after itself, control macros and all, so you can go straight on to the next one:

```c
#define RC_ARRAY_TYPE weapon
#include "richc/array.template.h"

#define RC_ARRAY_TYPE potion
#include "richc/array.template.h"
```

## Where to put them

Generate each type *once*, somewhere everyone who needs it can see it.

![A shared type is generated in a header which every file includes, and a private one in its own .c file](images/template-sharing.svg)

- **Lots of files need it?** Put it in a header with an include guard, straight after the type itself.
- **Only one file needs it?** Put it at the top of that `.c` file, and keep it to yourself.

If you generate the same one twice in a file, you'll get a screenful of "redefinition" errors. And if you generate it twice with different names, you'll get two types which don't mix, even though they're identical.

Before you make one, check that richc hasn't already done it. There's a header for each of the usual suspects:

| Header | What you get |
|---|---|
| `richc/array/f32.h` | `rc_view_f32`, `rc_span_f32` and `rc_array_f32`. There's one for each of `u8` to `u64`, `i8` to `i64`, `f32` and `f64` |
| `richc/array/str.h` | The same for strings. There's also `mstr.h` and `bitset.h` |
| `richc/math/array/vec3f.h` | The same for vectors. There's one for every vector, matrix and box, plus `quatf` and `rational` |

They're tiny. This is the whole of `vec3f.h`, apart from its comments:

```c
#ifndef RC_MATH_ARRAY_VEC3F_H_
#define RC_MATH_ARRAY_VEC3F_H_

#include "richc/math/vec3f.h"

#define RC_ARRAY_TYPE rc_vec3f
#define RC_ARRAY_NAME vec3f
#include "richc/array.template.h"

#endif // RC_MATH_ARRAY_VEC3F_H_
```

### Doesn't that make a lot of code?

Not really. Everything is `static inline`, so each `.c` file gets a private copy of just the functions it calls, and the little ones usually disappear into whatever called them. The rest leave nothing behind.

It does give the compiler a bit more to read. In a quick test, each new array type added about 5 ms to the build with clang, and 3 ms with gcc.

## Templates which need to know more

A type is enough for an array, but how do you sort monsters? It depends what you want, so you tell it that with a macro too:

```c
#define RC_SORT_TYPE monster
#define RC_SORT_KEY(m) ((m).health)
#define RC_SORT_KEY_TYPE uint32_t
#include "richc/algorithm/sort.template.h"
```

```c
rc_sort_monster(monsters.span);   // weakest first
```

`KEY` says which part of a monster to sort by. Keys are compared with `<`, and if that isn't what you want, add a `CMP`. It should be true if `a` goes before `b`:

```c
#define RC_SORT_TYPE monster
#define RC_SORT_NAME sort_by_name
#define RC_SORT_KEY(m) ((m).name)
#define RC_SORT_KEY_TYPE rc_str
#define RC_SORT_CMP(a, b) (rc_str_compare((a), (b)) < 0)
#include "richc/algorithm/sort.template.h"
```

We've already got an `rc_sort_monster`, so this one needs a `NAME`. For an algorithm, that's the function's whole name.

Sometimes the macro needs something else to do its job. That's what `CTX` is for. It's a type, and a pointer to one gets passed in and handed on to your macros. Here we're leaving the monsters where they are, and sorting a list of their indices instead:

```c
#define RC_SORT_TYPE uint32_t
#define RC_SORT_NAME sort_indices_by_health
#define RC_SORT_SPAN rc_span_u32
#define RC_SORT_CTX const rc_view_monster
#define RC_SORT_KEY(monsters, i) (rc_view_monster_get(*(monsters), (i)).health)
#define RC_SORT_KEY_TYPE uint32_t
#include "richc/algorithm/sort.template.h"
```

```c
sort_indices_by_health(order, &monsters.view);
```

Once you've learnt one, you've learnt them all. Searching, sorting, and finding the biggest or smallest all take the same macros. Hash tables have a `HASH` and an `EQUAL`, and the `foreach` ones have a `FUNC` to call for each thing they find. They're all in the [summary](#api-summary).

### Why not a function pointer?

That's how `qsort` does it. But then the sort can't see what your comparison does, so it has to call it, every single time, for the sake of one `<`.

![qsort calls your comparison through a pointer, while a generated sort has it built in](images/template-inline.svg)

With a macro, your comparison is compiled right into the sort. In a quick test on Linux, sorting a million integers was about twice as fast as `qsort`.

## Why not something else?

- **`void *` and a size.** You get one copy of the code, which works on anything. But nothing stops you putting a weapon in with the monsters, and you need a cast to get anything out. The compiler can't do much with a size it doesn't know, either.
- **One giant macro,** like `DEFINE_ARRAY(monster)`. It makes the same code, but you have to write it with a `\` on the end of every line. And the compiler thinks the whole lot is on the line where you used it, so you can't step through it in a debugger.
- **`_Generic`.** This picks one of several functions to suit the type it's given. But it can't *make* any, so you'd need to have written them all already. richc uses it for things like `rc_min`, where there's only a handful of types.

The price you pay is some long names, and having to ask for each type before you use it.

## When it goes wrong

If you use the generated code wrongly, you get a normal error. Here's clang, when we try to append a view of integers to an array of floats:

```
error: passing 'rc_view_u32' (aka 'struct rc_view_u32') to parameter of incompatible type
'rc_view_f32' (aka 'struct rc_view_f32')
```

Mistakes in the control macros are noisier, because one slip can break every function in the template. The trick is to ignore the torrent, and look at the first error. Here are the usual ones:

| What you see first | What you did |
|---|---|
| `RC_ARRAY_TYPE must be defined before including...` | Forgot it, or spelt it wrong |
| `unknown type name 'monster'` | Included the template before defining the type |
| `redefinition of 'rc_view_monster'` | Generated the same one twice |
| `no member named 'heath' in 'struct monster'` | Made a typo in a `KEY`. You get it once for each place it's used, and the notes underneath lead back to your macro |
| `invalid operands to binary expression` | Sorted structs without a `KEY` or a `CMP`, so it's trying to use `<` on them |
| `unknown type name 'rc_array_beast'` | Spelt `RC_ARRAY_NAME` wrong, perhaps. Nobody reads a macro they've never heard of, so you got the default name |

And there's one oddity. In C17, `bool` is itself a macro for `_Bool`, so an array of them comes out as `rc_array__Bool`. Setting the name to `bool` doesn't help, as that gets expanded too. Call it `flag`, or something like that.

### Debugging

The generated functions are real ones, so you can step into them and set breakpoints by name. This is what gdb says when you ask for a monster who isn't there:

```
#0  rc_view_monster_get (view=..., index=1) at richc/array.template.h
#1  total_health (monsters=...) at game.c
#2  main () at game.c
```

The assert is in the template, and your mistake is usually the next line down.

Inside the template you'll see names like `RC_ARRAY_PUSH_`, as that's what the source says. That's also what to search for, if you're looking for `rc_array_monster_push` and can't find it anywhere!

## Types which contain themselves

What if a tree node has a view of its children? The view needs the node, and the node needs the view. So do it in two goes: first just the types, and then the functions, once the struct is finished.

```c
typedef struct node node;

#define RC_ARRAY_TYPE node
#define RC_ARRAY_DECLARE_ONLY
#include "richc/array.template.h"

struct node {
    rc_view_node children;
    uint32_t value;
};

#define RC_ARRAY_TYPE node
#define RC_ARRAY_IMPL_ONLY
#include "richc/array.template.h"
```

This works for arrays, pools, genpools and hash tries. You need to give all the control macros both times.

## How it's implemented

### Making names

The heart of it is a macro which glues two bits of text together:

```c
#define RC_CONCAT_(a, b) a##b
#define RC_CONCAT(a, b)  RC_CONCAT_(a, b)
```

Why two? `##` doesn't expand what it's given, so on its own you'd get an array called `rc_array_RC_ARRAY_NAME`. Going through a second macro gives the preprocessor a chance to expand them first.

Then each template defines a macro for every name it's going to use, built up from yours:

```c
#define RC_ARRAY_ RC_CONCAT(rc_array_, RC_ARRAY_NAME)
#define RC_ARRAY_PUSH_ RC_CONCAT(RC_ARRAY_, _push)
```

![RC_ARRAY_PUSH_ is expanded a step at a time, until it's rc_array_monster_push](images/template-names.svg)

After that, the code is just C, with some of the names in capitals:

```c
static inline uint32_t RC_ARRAY_PUSH_(RC_ARRAY_ *array, RC_ARRAY_TYPE value, rc_arena *arena)
{
    uint32_t index = RC_ARRAY_PUSH_N_(array, 1, arena);

    array->data[index] = value;
    return index;
}
```

### What's in the header

![A template has a part which is only included once, then the controls, names, types, functions and cleanup for each type](images/template-anatomy.svg)

There's no include guard around a template, because it's meant to be included again and again. If it needs anything which shouldn't be repeated, like an `#include` or a shared struct, that part gets a guard of its own.

The cleanup at the end removes everything the template defined, and then everything *you* defined. That's why you never get the last type's `KEY` by accident.

### Templates made from templates

A pool keeps its slots in an array, so it just includes the array template to get one. A hash trie keeps its nodes in a pool, so it includes that, and gets the array too.

![Hash tries use pools, and genpools use handles, and pools, genpools, cached sorts and futures all use arrays](images/template-layers.svg)

They don't tread on each other's toes, because each template's macros start with its own name, and it only cleans up its own.

The searches and sorts share their `CTX`, `KEY` and `CMP` handling too. Each one passes its macros on to `algorithm/private/begin.template.h`, which fills in the defaults and gives back a way to get a key and a way to compare two. So they all behave the same way.

## Writing your own

Here's a whole one. It finds something in a view:

```c
// find.template.h
//
// Template for finding a value: the index of the first element equal to it, or RC_INDEX_NONE.
//
//   RC_FIND_TYPE         the element type (required)
//   RC_FIND_NAME         the function's name; defaults to rc_find_<type>
//   RC_FIND_VIEW         the view searched; defaults to rc_view_<type>
//   RC_FIND_EQUAL(a, b)  true if a and b are equal; defaults to (a) == (b)

#ifndef RC_FIND_TYPE
#  define RC_FIND_TYPE int
#  error "RC_FIND_TYPE must be defined before including find.template.h"
#endif

#ifndef RC_FIND_NAME
#  define RC_FIND_NAME RC_CONCAT(rc_find_, RC_FIND_TYPE)
#endif

#ifndef RC_FIND_VIEW
#  define RC_FIND_VIEW RC_CONCAT(rc_view_, RC_FIND_TYPE)
#endif

#ifndef RC_FIND_EQUAL
#  define RC_FIND_EQUAL(a, b) ((a) == (b))
#endif

#define RC_FIND_GET_ RC_CONCAT(RC_FIND_VIEW, _get)

// The index of the first element of view equal to value, or RC_INDEX_NONE.
static inline uint32_t RC_FIND_NAME(RC_FIND_VIEW view, RC_FIND_TYPE value)
{
    for (uint32_t i = 0; i < view.num; i++) {
        if (RC_FIND_EQUAL(RC_FIND_GET_(view, i), value)) {
            return i;
        }
    }
    return RC_INDEX_NONE;
}

#undef RC_FIND_GET_

#undef RC_FIND_EQUAL
#undef RC_FIND_VIEW
#undef RC_FIND_NAME
#undef RC_FIND_TYPE
```

And here it is at work:

```c
#define RC_FIND_TYPE rc_str
#define RC_FIND_NAME find_str
#define RC_FIND_VIEW rc_view_str
#define RC_FIND_EQUAL(a, b) rc_str_is_equal((a), (b))
#include "find.template.h"
```

To make yours fit in with the rest:

- Call it `something.template.h`, and list the control macros at the top.
- Start every macro with the template's name. Your own ones end with `_`, and control macros don't.
- Make everything `static inline`.
- Give an `#error` for anything that's missing. The `int` above it is just there to keep your editor happy when it opens the file by itself.
- `#undef` the lot at the end.

## Odds and ends

- **Your macros end up inside the template's functions.** So only use what you're given. Something called `i` might not be the `i` you're thinking of.
- **Keep them simple.** If a macro mentions `m` twice, the template might have to fetch it twice. For anything complicated, write a function and have the macro call that.
- **Threads don't matter here.** Generated code has no globals, so it's as thread safe as whatever you use it on.

## API summary

### Containers

These are all in `richc/`. Apart from `handle`, they take a `NAME` too, which defaults to the type.

| Template | What it makes | Control macros |
|---|---|---|
| `array.template.h` | A view, a span and an array | `TYPE` |
| `pool.template.h` | `rc_pool_<name>`, whose elements keep the same index until you remove them | `TYPE` |
| `genpool.template.h` | `rc_genpool_<name>`, a pool which knows when a handle is out of date | `TYPE`, and maybe `HANDLE` |
| `handle.template.h` | A handle type on its own, so you can keep its genpool private | `TYPE`, which is the whole name |
| `hash_trie.template.h` | `rc_hash_trie_<name>`, a set, or a map if you give it a value type | `KEY_TYPE`, `HASH`, and maybe `VALUE_TYPE`, `EQUAL` and `WIDTH` |
| `hash_index.template.h` | Functions to look things up in your own arrays, with an `rc_hash_index` | `KEY_TYPE`, `DATA_TYPE`, `KEY_AT`, `HASH`, and maybe `EQUAL` |
| `thread/future.template.h` | `rc_future_<name>`, for a task which returns something | `TYPE` |

The macros all start with the template's name, like `RC_POOL_TYPE`. `array`, `pool`, `genpool` and `hash_trie` also have `DECLARE_ONLY` and `IMPL_ONLY`.

### Searching and sorting

These are in `richc/algorithm/`. You need a `TYPE`, and everything else is optional.

| Template | What it makes |
|---|---|
| `sort.template.h` | `void rc_sort_<type>(span)`, which sorts in place. Equal elements may swap places |
| `lower_bound.template.h` | `uint32_t rc_lower_bound_<type>(view, key)`, the index of the first element which isn't before `key`, in a sorted view |
| `upper_bound.template.h` | `uint32_t rc_upper_bound_<type>(view, key)`, the same, but for the first element after `key` |
| `min_element.template.h` | `uint32_t rc_min_element_<type>(view)`, the index of the smallest |
| `max_element.template.h` | `uint32_t rc_max_element_<type>(view)`, the index of the largest |

| Control macro | What it's for |
|---|---|
| `TYPE` | The element type |
| `NAME` | The function's whole name |
| `VIEW`, or `SPAN` for a sort | The view to work on. It's `rc_view_<type>` by default |
| `KEY(e)` and `KEY_TYPE` | The part of an element to compare, and its type. You need both or neither |
| `CMP(a, b)` | True if key `a` goes before key `b`. It's `<` by default |
| `CTX` | The type of something extra to pass in. `KEY` and `CMP` then get a pointer to it first |
| `CACHED` | Sort only. Works out each key just once, in a scratch arena you pass last. It's good for slow ones |

### Visiting everything

These are in `richc/algorithm/` too. They make a function which calls `FUNC` for each thing in a container, and take a `NAME` and a `CTX` if you want them.

| Template | What `FUNC` gets |
|---|---|
| `bitset_foreach.template.h` | The index of each set bit |
| `hash_index_foreach.template.h` | The index of each entry in your data |
| `pool_foreach.template.h` | The pool, and the index of each element |
| `genpool_foreach.template.h` | The pool, and a handle to each element |
| `hash_trie_foreach.template.h` | The pool, and the index of each entry |

The last three need to know the container's whole type name, as `POOL`, or `TRIE` for a hash trie. Define `CONST` as well if you're only looking. A pool can't tell which elements are live without a bit of space to work in, so `pool_foreach` makes a function which wants a scratch arena as well.

### For writing your own

| Macro | What it does |
|---|---|
| `RC_CONCAT(a, b)` | Glues two names together, after expanding them |
| `RC_INDEX_NONE` | The index which means "not found" |
