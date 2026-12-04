#ifndef NOPEVIEW_NOPEVIEW_RESULT_H
#define NOPEVIEW_NOPEVIEW_RESULT_H

/*
 * Status codes returned by every NopeView C ABI function.
 *
 * NOPEVIEW_OK is zero; every other value reports a failure. Functions always
 * return the code directly and write their outputs through pointers.
 */

typedef enum nopeview_result {
    NOPEVIEW_OK = 0,
    NOPEVIEW_ERR_INVALID_ARGUMENT = 1,
    NOPEVIEW_ERR_OUT_OF_MEMORY = 2,
    NOPEVIEW_ERR_NOT_INITIALIZED = 3,
    NOPEVIEW_ERR_UNSUPPORTED = 4,
    NOPEVIEW_ERR_IO = 5,
    NOPEVIEW_ERR_DECODE = 6,
    NOPEVIEW_ERR_INVALID_STATE = 7,
    NOPEVIEW_ERR_CANCELLED = 8,
    NOPEVIEW_ERR_BUFFER_TOO_SMALL = 9,
    NOPEVIEW_ERR_NOT_FOUND = 10,
    NOPEVIEW_ERR_PLUGIN = 11,
    NOPEVIEW_ERR_INTERNAL = 12
} nopeview_result_t;

#endif /* NOPEVIEW_NOPEVIEW_RESULT_H */
