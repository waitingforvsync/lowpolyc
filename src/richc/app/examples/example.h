// example.h
//
// What each example defines, for the entry points every example shares: main natively, and on
// wasm the start function the page calls.

#ifndef RC_EXAMPLE_H_
#define RC_EXAMPLE_H_

#include <stdint.h>

// Run the example, returning rc_app_run's result.
int32_t example_run(void);

#endif // RC_EXAMPLE_H_
