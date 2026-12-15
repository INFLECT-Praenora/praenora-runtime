/* The simulation core service praenora.sim-core@0: running one verified simulation of a model, as
 * a request document, through the engine of a service provider
 * (docs/specs/sim-core-service.md, which is normative).
 *
 * A module declares the service in its manifest (REQUIRES_SERVICES praenora.sim-core@0.0 in
 * praenora_add_module()) and gets this table from its host API:
 *     get_service(context, PRAENORA_SIM_CORE_SERVICE, 17, PRAENORA_SIM_CORE_SERVICE_MAJOR).
 * It accepts the table when header.abi_major is PRAENORA_SIM_CORE_SERVICE_MAJOR,
 * header.reserved is 0 and header.struct_size is at least PRAENORA_SIM_CORE_V0_BASE_SIZE; a later
 * minor version only appends functions, which a module uses only when struct_size covers them.
 *
 * simulate() runs one simulation: request_json is the request document {"model": {"kind", "id",
 * "scenario"}, "duration", "interval", "observables", "engine", "parameters", "verify", "bounds",
 * "cross_engine", "tolerance"}, of which only "model" is required; model is the model's text for
 * the kinds "sbml" and "antimony" and empty for "composite" and "curated", which the request
 * names. On success it writes the result document {"results", "engine", "verification",
 * "settings"} to result_json: the time points and the observables' values, the engine that ran,
 * what the verification found and the settings the run used. describe() lists the model kinds the
 * provider offers, the engines it has and its default engine.
 *
 * Conventions are those of abi.h: only fixed-width integers, size_t, pointers, length-delimited
 * UTF-8 (praenora_bytes) and sinks cross the table; no exception or longjmp leaves a function.
 *   - Sinks are module-owned: the provider writes to them during the call only. Every sink is
 *     required (INVALID_ARGUMENT when it or its write function is NULL; nothing is written when
 *     error_json is the one missing). A refused write ends the call with the status write()
 *     returned, after an error document to error_json when the refusing sink is another one.
 *   - Inputs are borrowed for the call; their data may be NULL only when their size is 0.
 *   - Order of work: argument checks; the size limits below (RESOURCE_EXHAUSTED before anything
 *     is parsed); the request (a JSON object, its members and their types, INVALID_ARGUMENT with
 *     details.pointer); the model's bytes (text for "sbml" and "antimony", none for the other
 *     kinds), then the rules of that text, which refuse text that would make an engine read a
 *     file or an address (DATA_INVALID); the size of the time grid (RESOURCE_EXHAUSTED); what the
 *     provider does not offer (UNSUPPORTED); cancellation; a provider's checks of an SBML
 *     document (DATA_INVALID); the rule for engines that cannot share a process (INVALID_STATE);
 *     the simulation; then result_json. A request a check refuses never reaches the engine.
 *   - Threading: describe() and simulate() may be called from any thread, concurrently. A
 *     simulation in progress is not interruptible.
 *   - host: the calling instance's host API, valid for the call (NULL means: no logging and no
 *     cancellation). The provider checks host->struct_size before each callback, polls
 *     cancel_requested() once before the simulation starts, returning CANCELLED, logs what it can
 *     attribute to the call through host, and never keeps host.
 *   - Statuses are the general codes of status.h, or the status a refusing sink returned. A failed
 *     call writes an error document of the pmp-error shape {"code", "message", "details"} to
 *     error_json, with details.service "praenora.sim-core" and, where they apply,
 *     details.pointer (in the request), details.limit (the size limit exceeded: "request",
 *     "model", "points" or "result", or a provider's own), details.reason (what is wrong with the
 *     model's text, what the provider does not offer, or an engine clash), details.rule (the rule
 *     of the model's text that refused it), details.engine (an engine the provider cannot
 *     use, or that clashes), details.engine_in_use (the engine that holds the process) or
 *     details.engine_error (a failure the engine raised).
 *   - Results are the same bytes for the same request, model, engine and environment: nothing
 *     measured on a clock enters a result document, and a number that is not finite is null.
 *
 * C99 and C++. Besides abi.h and status.h, this header depends only on <stddef.h> and
 * <stdint.h>. */
#ifndef PRAENORA_SDK_SIM_CORE_H
#define PRAENORA_SDK_SIM_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "status.h"

/* The service's name (17 bytes) and version. A module asks for the major; the table's header
 * reports the minor the provider implements. */
#define PRAENORA_SIM_CORE_SERVICE "praenora.sim-core"
#define PRAENORA_SIM_CORE_SERVICE_MAJOR 0u
#define PRAENORA_SIM_CORE_SERVICE_MINOR 0u

/* Size limits, checked before anything is parsed, and the largest time grid. Larger inputs are
 * refused with RESOURCE_EXHAUSTED, with details.limit naming the input. */
/* The request document of simulate(), in bytes (1 MiB). */
#define PRAENORA_SIM_CORE_MAX_REQUEST_SIZE ((size_t)1024 * 1024)
/* The model of simulate(), in bytes (8 MiB). */
#define PRAENORA_SIM_CORE_MAX_MODEL_SIZE ((size_t)8 * 1024 * 1024)
/* The time points of one simulation: max(2, round(duration / interval) + 1) must not exceed it
 * (a million). */
#define PRAENORA_SIM_CORE_MAX_POINTS ((uint64_t)1000000)

#ifdef __cplusplus
extern "C" {
#endif

/* The v0 table. Every function is required. */
typedef struct praenora_sim_core_v0 {
    praenora_api_header header; /* abi_major: the service major (0); abi_minor; struct_size */
    void* context;              /* the provider's; pass it to every function */
    /* clang-format off */
    /* {"service", "version" {major, minor}, "engine" {...}, "model_kinds": [...], "engines":
       [...], "sbml_engines": [...] or null, "default_engine"}. Thread-safe, free of side
       effects, the same bytes every time. */
    praenora_status (PRAENORA_CALL *describe)(void* context, praenora_sink* out_json);
    /* Runs one simulation of a model. request_json: the request document; model: the model's
       text for the kinds "sbml" and "antimony", otherwise empty. On success writes the result
       document {"results", "engine", "verification", "settings"} to result_json. */
    praenora_status (PRAENORA_CALL *simulate)(void* context, const praenora_host_api* host,
        praenora_bytes request_json, praenora_bytes model, praenora_sink* result_json,
        praenora_sink* error_json);
    /* clang-format on */
} praenora_sim_core_v0;

/* Size of the v0.0 table, up to the end of simulate: a table of major 0 is at least this large.
 * Frozen at the v0.0 layout, as PRAENORA_HOST_API_V0_BASE_SIZE is. */
#define PRAENORA_SIM_CORE_V0_BASE_SIZE                                                             \
    (offsetof(praenora_sim_core_v0, simulate) + sizeof(((praenora_sim_core_v0*)0)->simulate))

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PRAENORA_SDK_SIM_CORE_H */
