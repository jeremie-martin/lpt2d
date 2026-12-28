#include "bindings.h"

NB_MODULE(_lpt2d, m) {
    m.doc() = "lpt2d core C++ bindings";

    // Suppress leak warnings at interpreter shutdown — these are false positives
    // caused by Python module cleanup ordering, not actual memory leaks.
    nb::set_leak_warnings(false);

    bind_model(m);
    bind_measures(m);
    bind_session(m);
}
