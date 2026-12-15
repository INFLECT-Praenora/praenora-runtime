/* Compiled as C99, with the project's warnings, into praenora_unit_tests. It includes the
 * simulation core service header (praenora/sdk/sim_core.h), fills a service table in plain C,
 * calls through it, and reports the layout the C compiler sees so that SimCoreAbi tests can
 * compare it with the C++ view. */
#include <praenora/sdk/sim_core.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

int praenora_sim_core_c99_check(void);
void praenora_sim_core_c99_layout(size_t* out);

/* Compile-time checks: a false condition gives a negative array size and stops the build. */
#define C99_REQUIRE(name, condition) typedef char c99_require_##name[(condition) ? 1 : -1]

C99_REQUIRE(service_major_is_zero, PRAENORA_SIM_CORE_SERVICE_MAJOR == 0u);
C99_REQUIRE(service_minor_is_zero, PRAENORA_SIM_CORE_SERVICE_MINOR == 0u);
C99_REQUIRE(service_name_length, sizeof(PRAENORA_SIM_CORE_SERVICE) - 1 == 17);
C99_REQUIRE(request_limit, PRAENORA_SIM_CORE_MAX_REQUEST_SIZE == (size_t)1048576);
C99_REQUIRE(model_limit, PRAENORA_SIM_CORE_MAX_MODEL_SIZE == (size_t)8388608);
C99_REQUIRE(points_limit, PRAENORA_SIM_CORE_MAX_POINTS == (uint64_t)1000000);
C99_REQUIRE(table_header_first, offsetof(praenora_sim_core_v0, header) == 0);
C99_REQUIRE(table_base_size, PRAENORA_SIM_CORE_V0_BASE_SIZE == sizeof(praenora_sim_core_v0));

/* A table whose simulate writes the size of the model as the result, and refuses a request that
 * is empty with an error document, as the service refuses what is not a JSON object. */
static int simulations = 0;

static praenora_status write_text(praenora_sink* sink, const char* data, size_t size) {
    if (sink == NULL || sink->write == NULL) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    return sink->write(sink->context, data, size);
}

static praenora_status PRAENORA_CALL c_describe(void* context, praenora_sink* out_json) {
    static const char text[] = "{\"service\":\"" PRAENORA_SIM_CORE_SERVICE "\"}";
    (void)context;
    return write_text(out_json, text, sizeof text - 1);
}

static praenora_status PRAENORA_CALL c_simulate(void* context, const praenora_host_api* host,
                                                praenora_bytes request_json, praenora_bytes model,
                                                praenora_sink* result_json,
                                                praenora_sink* error_json) {
    static const char result[] = "{\"engine\":\"c\",\"results\":{\"time\":[0.0,1.0]}}";
    static const char refusal[] = "{\"code\":2,\"details\":{\"pointer\":\"\",\"service\":"
                                  "\"praenora.sim-core\"},\"message\":\"not an object\"}";
    praenora_status status;
    (void)context;
    (void)host;
    if (result_json == NULL || error_json == NULL ||
        (request_json.data == NULL && request_json.size != 0) ||
        (model.data == NULL && model.size != 0)) {
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    if (request_json.size == 0) {
        (void)write_text(error_json, refusal, sizeof refusal - 1);
        return PRAENORA_STATUS_INVALID_ARGUMENT;
    }
    status = write_text(result_json, result, sizeof result - 1);
    if (status == PRAENORA_STATUS_OK) {
        simulations += 1;
    }
    return status;
}

static const praenora_sim_core_v0 c_table = {
    .header = {.abi_major = PRAENORA_SIM_CORE_SERVICE_MAJOR,
               .abi_minor = PRAENORA_SIM_CORE_SERVICE_MINOR,
               .struct_size = (uint32_t)sizeof(praenora_sim_core_v0),
               .reserved = 0u},
    .context = NULL,
    .describe = c_describe,
    .simulate = c_simulate,
};

/* A sink that appends into a fixed buffer. */
typedef struct capture {
    char data[128];
    size_t size;
} capture;

static praenora_status PRAENORA_CALL capture_write(void* context, const char* data, size_t size) {
    capture* sink = (capture*)context;
    if (size > sizeof sink->data - sink->size) {
        return PRAENORA_STATUS_RESOURCE_EXHAUSTED;
    }
    memcpy(sink->data + sink->size, data, size);
    sink->size += size;
    return PRAENORA_STATUS_OK;
}

int praenora_sim_core_c99_check(void) {
    const praenora_sim_core_v0* table = &c_table;
    const void* as_service = table; /* what get_service returns */
    const praenora_api_header* header = (const praenora_api_header*)as_service;
    capture text = {{0}, 0};
    capture result = {{0}, 0};
    capture error = {{0}, 0};
    praenora_sink text_sink;
    praenora_sink result_sink;
    praenora_sink error_sink;
    praenora_bytes request;
    praenora_bytes model;
    praenora_bytes none;

    simulations = 0;
    if (strcmp(PRAENORA_SIM_CORE_SERVICE, "praenora.sim-core") != 0 ||
        strlen(PRAENORA_SIM_CORE_SERVICE) != 17) {
        return 1;
    }
    if (header->abi_major != PRAENORA_SIM_CORE_SERVICE_MAJOR || header->reserved != 0u ||
        header->struct_size < PRAENORA_SIM_CORE_V0_BASE_SIZE) {
        return 2;
    }
    text_sink.context = &text;
    text_sink.write = capture_write;
    result_sink.context = &result;
    result_sink.write = capture_write;
    error_sink.context = &error;
    error_sink.write = capture_write;
    if (table->describe(table->context, &text_sink) != PRAENORA_STATUS_OK ||
        text.size != strlen("{\"service\":\"praenora.sim-core\"}")) {
        return 3;
    }
    request.data = "{\"model\":{\"kind\":\"sbml\"}}";
    request.size = strlen(request.data);
    model.data = "<sbml/>";
    model.size = 7;
    if (table->simulate(table->context, NULL, request, model, &result_sink, &error_sink) !=
            PRAENORA_STATUS_OK ||
        result.size == 0 || error.size != 0 || simulations != 1) {
        return 4;
    }
    none.data = NULL;
    none.size = 0;
    if (table->simulate(table->context, NULL, none, none, &result_sink, &error_sink) !=
            PRAENORA_STATUS_INVALID_ARGUMENT ||
        error.size == 0 || simulations != 1) {
        return 5;
    }
    if (table->simulate(table->context, NULL, request, model, NULL, &error_sink) !=
        PRAENORA_STATUS_INVALID_ARGUMENT) {
        return 6;
    }
    return 0;
}

void praenora_sim_core_c99_layout(size_t* out) {
    out[0] = sizeof(praenora_sim_core_v0);
    out[1] = offsetof(praenora_sim_core_v0, header);
    out[2] = offsetof(praenora_sim_core_v0, context);
    out[3] = offsetof(praenora_sim_core_v0, describe);
    out[4] = offsetof(praenora_sim_core_v0, simulate);
    out[5] = PRAENORA_SIM_CORE_V0_BASE_SIZE;
}
