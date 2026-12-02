// Helpers for white-box tests of code that compiles JSON Schemas (document/schema.hpp).
// Header-only.
#ifndef PRAENORA_TESTS_SUPPORT_SCHEMA_FIXTURES_HPP
#define PRAENORA_TESTS_SUPPORT_SCHEMA_FIXTURES_HPP

#include "document/schema.hpp"

#include <cstddef>
#include <limits>

namespace praenora::test {

// While one lives, compiling any schema that nests at all needs a thread of its own, and that
// thread cannot be started: the compilation fails as it does on a host that has run out of
// threads or address space (RESOURCE_EXHAUSTED). Validations stay on the caller's thread, so
// they still work. Compile what the code under test caches (the schemas of the registry) before
// creating one, or that compilation is what fails. The destructor restores the real settings.
class SchemaThreadsCannotStart {
public:
    SchemaThreadsCannotStart() {
        detail::set_stack_tuning_for_testing(std::numeric_limits<std::size_t>::max(), 100, 0);
        detail::set_thread_failure_for_testing(true);
    }
    ~SchemaThreadsCannotStart() {
        detail::set_thread_failure_for_testing(false);
        detail::reset_stack_tuning_for_testing();
    }
    SchemaThreadsCannotStart(const SchemaThreadsCannotStart&) = delete;
    SchemaThreadsCannotStart& operator=(const SchemaThreadsCannotStart&) = delete;
};

} // namespace praenora::test

#endif // PRAENORA_TESTS_SUPPORT_SCHEMA_FIXTURES_HPP
