#ifndef _MEMCPY_TEST_H
#define _MEMCPY_TEST_H

// Runs memcpy against a range of lengths and src/dest alignments, printing
// each result over UART. Panics if any case fails.
void memcpy_test_run(void);

#endif  // _MEMCPY_TEST_H
