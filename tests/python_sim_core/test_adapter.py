"""Tests of the Python adapter of the provider sim-core, praenora_sim_core.

The adapter turns the service's checked request into a call of the simulation library's simulate()
and the library's result into the service's result document. The tests run against stub libraries
of both shapes the library has had (stubs/old: the older shape, that of the Python environment
0.1.0; stubs/new: the newer shape, that of the library's commit 3a5ef6c and later), with the
standard library only: the interpreter runs isolated, and support.py puts the directories of
praenora.sdk, of the adapter and of the stub of the shape a test asks for on the import path.
"""

import dataclasses
import importlib
import json
import math
import sys
import threading
import unittest
from unittest import mock

import support
from praenora.sdk import Cancelled, Error, LogLevel, Status
from praenora_sim_core import Service, adapter

TEXT = "<sbml>stub</sbml>"
EQUAL_NOTE = ("cross-engine check (tellurium) could not run: cross engine equals primary engine "
              "(tellurium), so it is not an independent check")
FAILED_NOTE = ("cross-engine check (stub-second) could not run: isolated stub-second run failed: "
               "boom")

# SBML documents that declare packages. Their external model definition names a file that does not
# exist: a test never makes a model read a file.
CORE = "http://www.sbml.org/sbml/level3/version1/core"
COMP = "http://www.sbml.org/sbml/level3/version1/comp/version1"
FBC = "http://www.sbml.org/sbml/level3/version1/fbc/version2"
EXTERNAL = ('<model id="m"/><comp:listOfExternalModelDefinitions><comp:externalModelDefinition '
            'comp:id="e" comp:source="absent-model.xml"/></comp:listOfExternalModelDefinitions>'
            '</sbml>')
COMP_REQUIRED = ('<sbml xmlns="%s" xmlns:comp="%s" comp:required="true" level="3" version="1">'
                 % (CORE, COMP)) + EXTERNAL
COMP_NOT_REQUIRED = ('<sbml xmlns="%s" xmlns:comp="%s" comp:required="false" level="3" '
                     'version="1">' % (CORE, COMP)) + EXTERNAL
COMP_LEVEL_2 = ('<sbml xmlns="http://www.sbml.org/sbml/level2/version4" xmlns:comp="%s" level="2" '
                'version="4"><model id="m"/></sbml>' % COMP)
FBC_REQUIRED = ('<sbml xmlns="%s" xmlns:fbc="%s" fbc:required="true" level="3" version="1">'
                '<model id="m"/></sbml>' % (CORE, FBC))
FBC_NOT_REQUIRED = ('<sbml xmlns="%s" xmlns:fbc="%s" fbc:required="false" level="3" version="1">'
                    '<model id="m"/></sbml>' % (CORE, FBC))
LEVEL_2_REQUIRED = ('<sbml xmlns="http://www.sbml.org/sbml/level2/version4" '
                    'xmlns:x="http://example.org/annotations" x:required="true" level="2" '
                    'version="4"><model id="m"/></sbml>')


class LibraryCase:
    """What the tests share: a stub library of the shape that SHAPE names, and helpers."""

    SHAPE = None

    def setUp(self):
        super().setUp()
        self.library = support.use_stub(self.SHAPE)
        self.contract = self.library.contract
        self.engines = self.library.engines
        self.description = adapter.describe_document(self.library)

    def refusal(self, call, code, details=None):
        with self.assertRaises(Error) as caught:
            call()
        self.assertEqual(caught.exception.code, code)
        if details is not None:
            self.assertEqual(caught.exception.details, details)
        return caught.exception

    def reduced_request(self, *removed):
        """The library's request dataclass without some members."""
        fields = []
        for member in dataclasses.fields(self.contract.SimulationRequest):
            if member.name in removed:
                continue
            if member.default is not dataclasses.MISSING:
                fields.append((member.name, member.type, dataclasses.field(default=member.default)))
            else:
                fields.append((member.name, member.type,
                               dataclasses.field(default_factory=member.default_factory)))
        return dataclasses.make_dataclass("SimulationRequest", fields)

    def result(self, results, **verification):
        """A result of the stub library, as the library's simulate() returns it."""
        report = {"passed": True, "ran": True, "finite": True, "admissible": {},
                  "cross_engine": None, "notes": []}
        report.update(verification)
        return self.contract.SimulationResult(
            results=results, engine="tellurium", wall_s=0.25,
            verification=self.contract.VerificationReport(**report), trace={})


class AdapterCase(LibraryCase):
    """The tests of the adapter's functions."""

    # describe -------------------------------------------------------------------------------

    def test_describe_lists_engines_and_kinds(self):
        self.assertEqual(self.description, {
            "model_kinds": ["antimony", "curated", "sbml"],
            "engines": ["stub-bound", "stub-second", "tellurium"],
            "sbml_engines": ["stub-second", "tellurium"],
            "default_engine": "tellurium",
        })

    def test_describe_never_offers_composite(self):
        self.assertNotIn("composite", self.description["model_kinds"])

    def test_describe_offers_curated_only_with_models_db(self):
        self.library.models_db.AVAILABLE = False
        description = adapter.describe_document(self.library)
        self.assertEqual(description["model_kinds"], ["antimony", "sbml"])
        library = type(self.library)(contract=self.contract, engines=self.engines, models_db=None)
        self.assertEqual(adapter.describe_document(library)["model_kinds"], ["antimony", "sbml"])

    def test_describe_offers_antimony_only_with_a_model_format(self):
        with mock.patch.object(self.contract, "SimulationRequest",
                               self.reduced_request("model_format")):
            kinds = adapter.describe_document(self.library)["model_kinds"]
        self.assertEqual(kinds, ["curated", "sbml"])

    def test_describe_sorts_by_utf8_bytes(self):
        installed = ["tellurium", "éx", "Zz", "stub-second"]
        with mock.patch.object(self.engines, "_INSTALLED", installed):
            description = adapter.describe_document(self.library)
        self.assertEqual(description["engines"], ["Zz", "stub-second", "tellurium", "éx"])
        self.assertEqual(description["sbml_engines"], ["stub-second", "tellurium"])

    def test_describe_chooses_another_default_when_the_library_default_is_missing(self):
        with mock.patch.object(self.engines, "_INSTALLED", ["stub-bound", "stub-second"]):
            description = adapter.describe_document(self.library)
        self.assertEqual(description["engines"], ["stub-bound", "stub-second"])
        self.assertEqual(description["sbml_engines"], ["stub-second"])
        self.assertEqual(description["default_engine"], "stub-second")

    def test_describe_refuses_a_library_that_cannot_run_sbml(self):
        with mock.patch.object(self.engines, "_INSTALLED", ["stub-bound"]):
            error = self.refusal(lambda: adapter.describe_document(self.library),
                                 Status.UNSUPPORTED)
        self.assertEqual(error.details["reason"], "engine-not-installed")

    # the model's text and the library's arguments ------------------------------------------

    def test_antimony_without_line_feed_is_text(self):
        text = "S1 -> ; k1*S1; k1 = 0.1; S1 = 10"
        model, kwargs = adapter.call_arguments(
            self.library, support.antimony(observables=["S1"]), text, self.description)
        self.assertEqual(model, text + "\n")
        self.assertTrue(model.endswith("\n"))
        self.assertEqual(kwargs["model_format"], "antimony")

    def test_sbml_text_gets_a_line_feed_only_when_it_has_none(self):
        model, kwargs = adapter.call_arguments(
            self.library, support.sbml(), TEXT, self.description)
        self.assertEqual(model, TEXT + "\n")
        self.assertNotIn("model_format", kwargs)
        text = "<sbml>\n</sbml>"
        self.assertEqual(
            adapter.call_arguments(self.library, support.sbml(), text, self.description)[0], text)

    def test_call_arguments_map_every_member(self):
        request = support.sbml(
            duration=100, interval=25, observables=["S1", "S2"], engine="stub-second",
            parameters={"k": 1}, verify=["ran", "finite", "admissible"], bounds={"S1": [0, None]},
            cross_engine="tellurium", tolerance=0.01)
        _, kwargs = adapter.call_arguments(self.library, request, TEXT, self.description)
        # The check "finite" is made by the adapter, so the library is not asked for it.
        self.assertEqual(kwargs, {
            "duration": 100.0, "interval": 25.0, "observables": ["S1", "S2"],
            "engine": "stub-second", "parameters": {"k": 1}, "verify": ("ran", "admissible"),
            "bounds": {"S1": [0, None]}, "cross_engine": "tellurium", "tolerance": 0.01})
        self.assertIsInstance(kwargs["duration"], float)

    def test_call_arguments_take_the_defaults_of_the_service(self):
        _, kwargs = adapter.call_arguments(self.library, support.sbml(), TEXT, self.description)
        self.assertEqual(kwargs, {"duration": 3600.0, "interval": 60.0, "engine": "tellurium",
                                  "verify": ("ran", "admissible")})

    def test_call_arguments_take_the_default_engine_of_describe(self):
        with mock.patch.object(self.engines, "_INSTALLED", ["stub-bound", "stub-second"]):
            description = adapter.describe_document(self.library)
        _, kwargs = adapter.call_arguments(self.library, support.sbml(), TEXT, description)
        self.assertEqual(kwargs["engine"], "stub-second")

    def test_a_cross_engine_equal_to_the_engine_is_not_passed(self):
        _, kwargs = adapter.call_arguments(
            self.library, support.sbml(engine="stub-second", cross_engine="stub-second"), TEXT,
            self.description)
        self.assertNotIn("cross_engine", kwargs)
        _, kwargs = adapter.call_arguments(
            self.library, support.sbml(cross_engine="tellurium"), TEXT, self.description)
        self.assertNotIn("cross_engine", kwargs)

    def test_cross_engine_on_curated_passes_through(self):
        _, kwargs = adapter.call_arguments(
            self.library, support.curated(cross_engine="stub-second"), None, self.description)
        self.assertEqual(kwargs["cross_engine"], "stub-second")

    # what the library cannot do -------------------------------------------------------------

    def test_request_member_the_library_lacks_is_unsupported(self):
        with mock.patch.object(self.contract, "SimulationRequest",
                               self.reduced_request("tolerance")):
            self.refusal(
                lambda: adapter.check_supported(
                    self.library, self.description, support.sbml(tolerance=0.1)),
                Status.UNSUPPORTED, {"reason": "member", "pointer": "/tolerance"})
            adapter.check_supported(self.library, self.description, support.sbml(duration=5))

    def test_kind_not_offered_is_unsupported(self):
        self.library.models_db.AVAILABLE = False
        description = adapter.describe_document(self.library)
        self.refusal(
            lambda: adapter.check_supported(self.library, description, support.curated()),
            Status.UNSUPPORTED,
            {"reason": "model-kind", "pointer": "/model/kind", "model_kinds": ["antimony", "sbml"]})
        self.refusal(
            lambda: adapter.check_supported(
                self.library, description, {"model": {"kind": "composite", "id": "x"}}),
            Status.UNSUPPORTED,
            {"reason": "model-kind", "pointer": "/model/kind", "model_kinds": ["antimony", "sbml"]})

    def test_unsupported_checks_run_in_the_order_kind_engine_cross_engine_member(self):
        self.library.models_db.AVAILABLE = False
        description = adapter.describe_document(self.library)
        members = {"engine": "stub-bound", "cross_engine": "no-such", "tolerance": 0.1}
        with mock.patch.object(self.contract, "SimulationRequest",
                               self.reduced_request("tolerance")):
            reasons = []
            for request in (support.curated(**members), support.sbml(**members),
                            support.sbml(cross_engine="no-such", tolerance=0.1),
                            support.sbml(tolerance=0.1)):
                error = self.refusal(
                    lambda: adapter.check_supported(self.library, description, request),
                    Status.UNSUPPORTED)
                reasons.append((error.details["reason"], error.details["pointer"]))
        self.assertEqual(reasons, [("model-kind", "/model/kind"),
                                   ("engine-not-applicable", "/engine"),
                                   ("engine-not-installed", "/cross_engine"),
                                   ("member", "/tolerance")])

    def test_engine_not_installed(self):
        self.refusal(
            lambda: adapter.gate_engine(self.library, "no-such-engine",
                                        description=self.description),
            Status.UNSUPPORTED,
            {"reason": "engine-not-installed", "pointer": "/engine", "engine": "no-such-engine"})
        self.refusal(
            lambda: adapter.gate_engine(self.library, "no-such-engine", "/cross_engine",
                                        description=self.description),
            Status.UNSUPPORTED,
            {"reason": "engine-not-installed", "pointer": "/cross_engine",
             "engine": "no-such-engine"})

    def test_engine_not_applicable(self):
        self.refusal(
            lambda: adapter.gate_engine(self.library, "stub-bound", description=self.description),
            Status.UNSUPPORTED,
            {"reason": "engine-not-applicable", "pointer": "/engine", "engine": "stub-bound"})

    def test_the_engines_that_run_sbml_pass_the_gate(self):
        for engine in ("tellurium", "stub-second"):
            self.assertIsNone(
                adapter.gate_engine(self.library, engine, description=self.description))

    def test_scenario_the_library_cannot_take_is_unsupported(self):
        original = self.contract.simulate

        def simulate(model, request=None, **kwargs):
            return original(model, request, **kwargs)

        with mock.patch.object(self.contract, "simulate", simulate):
            self.refusal(
                lambda: adapter.check_supported(
                    self.library, self.description, support.curated(scenario="s1")),
                Status.UNSUPPORTED, {"reason": "member", "pointer": "/model/scenario"})
            adapter.check_supported(self.library, self.description, support.curated())
            _, kwargs = adapter.call_arguments(
                self.library, support.curated(), None, self.description)
        self.assertNotIn("scenario", kwargs)

    def test_curated_passes_the_slug_and_the_scenario(self):
        model, kwargs = adapter.call_arguments(
            self.library, support.curated(scenario="s1"), None, self.description)
        self.assertEqual(model, "stub-card")
        self.assertEqual(kwargs["scenario"], "s1")
        # The card names the observables, so they are not passed; the grid is the service's.
        self.assertNotIn("observables", kwargs)
        self.assertNotIn("model_format", kwargs)
        self.assertEqual((kwargs["duration"], kwargs["interval"]), (3600.0, 60.0))
        _, kwargs = adapter.call_arguments(
            self.library, support.curated(), None, self.description)
        self.assertNotIn("scenario", kwargs)

    def test_unknown_slug_is_data_invalid(self):
        error = self.refusal(
            lambda: adapter.call_arguments(
                self.library, support.curated("no-such-card"), None, self.description),
            Status.DATA_INVALID)
        self.assertIn("no-such-card", error.details["engine_error"])

    # the engine clash -----------------------------------------------------------------------

    def test_clash_records_the_first_engine(self):
        clash = adapter.EngineClash()
        self.assertIsNone(clash.engine)
        clash.check_and_record("sbml", "tellurium")
        clash.check_and_record("sbml", "tellurium")
        self.assertEqual(clash.engine, "tellurium")

    def test_clash_refuses_another_engine(self):
        clash = adapter.EngineClash()
        clash.check_and_record("sbml", "tellurium")
        error = self.refusal(lambda: clash.check_and_record("sbml", "stub-second"),
                             Status.INVALID_STATE,
                             {"reason": "engine-clash", "engine": "stub-second",
                              "engine_in_use": "tellurium"})
        self.assertIn("isolation: process", error.message)
        self.assertEqual(clash.engine, "tellurium")

    def test_clash_does_not_guard_other_kinds(self):
        clash = adapter.EngineClash()
        clash.check_and_record("composite", "stub-second")
        self.assertIsNone(clash.engine)
        clash.check_and_record("sbml", "tellurium")
        clash.check_and_record("composite", "stub-second")
        self.assertEqual(clash.engine, "tellurium")

    def test_antimony_counts_tellurium(self):
        clash = adapter.EngineClash()
        error = self.refusal(lambda: clash.check_and_record("antimony", "stub-second"),
                             Status.INVALID_STATE,
                             {"reason": "engine-clash", "engine": "stub-second",
                              "engine_in_use": "tellurium"})
        self.assertIn("isolation: process", error.message)
        self.assertIsNone(clash.engine)
        clash.check_and_record("antimony", "tellurium")
        self.assertEqual(clash.engine, "tellurium")
        self.refusal(lambda: clash.check_and_record("sbml", "stub-second"), Status.INVALID_STATE,
                     {"reason": "engine-clash", "engine": "stub-second",
                      "engine_in_use": "tellurium"})

    def test_antimony_is_compared_with_the_recorded_engine_too(self):
        clash = adapter.EngineClash()
        clash.check_and_record("sbml", "stub-second")
        self.refusal(lambda: clash.check_and_record("antimony", "tellurium"),
                     Status.INVALID_STATE,
                     {"reason": "engine-clash", "engine": "tellurium",
                      "engine_in_use": "stub-second"})

    def test_curated_counts_like_antimony(self):
        clash = adapter.EngineClash()
        self.refusal(lambda: clash.check_and_record("curated", "stub-second"),
                     Status.INVALID_STATE,
                     {"reason": "engine-clash", "engine": "stub-second",
                      "engine_in_use": "tellurium"})
        self.assertIsNone(clash.engine)
        clash.check_and_record("curated", "tellurium")
        self.assertEqual(clash.engine, "tellurium")
        self.refusal(lambda: clash.check_and_record("sbml", "stub-second"), Status.INVALID_STATE,
                     {"reason": "engine-clash", "engine": "stub-second",
                      "engine_in_use": "tellurium"})

    def test_clash_record_is_thread_safe(self):
        clash = adapter.EngineClash()
        barrier = threading.Barrier(16)
        outcomes = []

        def request(engine):
            barrier.wait()
            try:
                clash.check_and_record("sbml", engine)
                outcomes.append((engine, True))
            except Error:
                outcomes.append((engine, False))

        threads = [threading.Thread(target=request, args=(("tellurium", "stub-second")[i % 2],))
                   for i in range(16)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        winners = {engine for engine, passed in outcomes if passed}
        self.assertEqual(len(outcomes), 16)
        self.assertEqual(winners, {clash.engine})
        self.assertEqual(sum(1 for _, passed in outcomes if passed), 8)

    # exceptions -----------------------------------------------------------------------------

    def test_map_exception_keeps_a_praenora_error(self):
        error = Error(Status.INVALID_STATE, "kept", {"a": 1})
        self.assertIs(adapter.map_exception(error), error)
        cancelled = Cancelled("kept")
        self.assertIs(adapter.map_exception(cancelled), cancelled)

    def test_value_and_runtime_errors_are_data_invalid(self):
        for exception in (ValueError("not a model"), RuntimeError("not a model"),
                          LookupError("not a model")):
            error = adapter.map_exception(exception)
            self.assertEqual(error.code, Status.DATA_INVALID)
            self.assertEqual(error.details, {"engine_error": str(exception)})
            self.assertIn("not a model", error.message)

    def test_memory_error_is_resource_exhausted(self):
        error = adapter.map_exception(MemoryError("no room"))
        self.assertEqual(error.code, Status.RESOURCE_EXHAUSTED)
        self.assertIn("no room", error.details["engine_error"])

    def test_an_exception_of_exactly_the_type_exception_is_data_invalid(self):
        # What tellurium raises for an Antimony text that does not parse.
        error = adapter.map_exception(Exception("Antimony: Error in model string, line 1"))
        self.assertEqual(error.code, Status.DATA_INVALID)
        self.assertEqual(error.details, {"engine_error": "Antimony: Error in model string, line 1"})

    def test_a_subclass_outside_the_refusals_is_internal(self):
        class LibraryFailure(Exception):
            pass

        for exception in (LibraryFailure("x"), OSError("x"), ImportError("x"),
                          NotImplementedError("x"), RecursionError("x"), KeyboardInterrupt):
            if exception is KeyboardInterrupt:
                continue  # not an Exception: never mapped
            try:
                raise exception
            except Exception as caught:
                error = adapter.map_exception(caught)
            self.assertEqual(error.code, Status.INTERNAL, type(exception).__name__)
            self.assertIn("traceback", error.details)

    def test_only_the_librarys_own_call_can_refuse_a_model(self):
        for exception in (ValueError("x"), RuntimeError("x"), LookupError("x"), Exception("x")):
            try:
                raise exception
            except Exception as caught:
                error = adapter.map_exception(caught, refused=False)
            self.assertEqual(error.code, Status.INTERNAL, type(exception).__name__)
            self.assertEqual(error.details["engine_error"], "x")
        self.assertEqual(adapter.map_exception(MemoryError("x"), refused=False).code,
                         Status.RESOURCE_EXHAUSTED)
        kept = Error(Status.DATA_INVALID, "kept")
        self.assertIs(adapter.map_exception(kept, refused=False), kept)

    def test_other_exceptions_are_internal_with_a_traceback(self):
        try:
            raise TypeError("a bug")
        except TypeError as exception:
            error = adapter.map_exception(exception)
        self.assertEqual(error.code, Status.INTERNAL)
        self.assertEqual(error.details["engine_error"], "a bug")
        self.assertTrue(error.details["traceback"][-1].startswith("TypeError"))
        self.assertIn("a bug", error.message)

    # the result -----------------------------------------------------------------------------

    def test_result_document_converts_numbers(self):
        scalars = [self.contract.Scalar32(0.5)] * 2
        document = adapter.result_document(
            self.library,
            self.result({"time": [0.0, 1], "a": [math.nan, math.inf], "b": scalars, "c": None}),
            support.sbml(observables=["a", "b", "c"], duration=1, interval=1), self.description)
        self.assertEqual(document["results"],
                         {"time": [0.0, 1.0], "a": [None, None], "b": [0.5, 0.5], "c": None})
        json.dumps(document, allow_nan=False)

    def test_compared_is_null_when_absent(self):
        cross = {"engine": "stub-second", "max_rel_diff": 0.5, "within_tolerance": True}
        document = adapter.result_document(
            self.library, self.result({"time": [0.0, 1.0], "a": [1.0, 2.0]}, cross_engine=cross),
            support.sbml(observables=["a"], cross_engine="stub-second"), self.description)
        self.assertEqual(document["verification"]["cross_engine"],
                         {"engine": "stub-second", "max_rel_diff": 0.5, "within_tolerance": True,
                          "compared": None})
        cross["compared"] = ["a"]
        document = adapter.result_document(
            self.library, self.result({"time": [0.0, 1.0], "a": [1.0, 2.0]}, cross_engine=cross),
            support.sbml(observables=["a"], cross_engine="stub-second"), self.description)
        self.assertEqual(document["verification"]["cross_engine"]["compared"], ["a"])

    def test_an_observable_the_library_left_out_has_no_values(self):
        document = adapter.result_document(
            self.library, self.result({"time": [0.0, 1.0], "a": [1.0, 2.0]}),
            support.sbml(observables=["a", "b", "time"]), self.description)
        self.assertEqual(document["results"], {"time": [0.0, 1.0], "a": [1.0, 2.0], "b": None})

    def test_result_document_has_four_members(self):
        document = adapter.result_document(
            self.library, self.result({"time": [0.0, 1.0], "a": [1.0, 2.0]}),
            support.sbml(observables=["a"]), self.description)
        self.assertEqual(set(document), {"engine", "results", "settings", "verification"})
        self.assertNotIn("trace", support.keys_below(document))
        self.assertNotIn("wall_s", support.keys_below(document))

    def test_finite_is_true_when_it_was_not_asked(self):
        document = adapter.result_document(
            self.library, self.result({"time": [0.0, 1.0], "a": [1.0, math.nan]}),
            support.sbml(observables=["a"], verify=["ran"]), self.description)
        verification = document["verification"]
        self.assertTrue(verification["finite"])
        self.assertIsNone(verification["admissible"])
        self.assertTrue(verification["passed"])


class ServiceCase(LibraryCase):
    """The tests of the service object and the order of its work."""

    def setUp(self):
        super().setUp()
        self.clash = adapter.EngineClash()
        self.service = Service(None, clash=self.clash)
        self.host = support.FakeHost()

    def run_call(self, request, text=TEXT, host=None):
        host = self.host if host is None else host
        with support.in_call(host):
            return self.service.simulate({"request": request, "model_text": text})

    def failure(self, request, code, text=TEXT, host=None):
        with self.assertRaises(Error) as caught:
            self.run_call(request, text, host)
        self.assertEqual(caught.exception.code, code)
        return caught.exception

    def last_call(self):
        return self.contract.CALLS[-1]

    def test_describe_is_the_same_every_time(self):
        first = self.service.describe(None)
        self.assertEqual(first, adapter.describe_document(self.library))
        self.assertEqual(self.service.describe({"ignored": True}), first)
        self.assertEqual(self.host.polls, 0)

    def test_a_simulation(self):
        document = self.run_call(support.sbml(observables=["S1"], duration=120, interval=60))
        self.assertEqual(document["engine"], "tellurium")
        self.assertEqual(document["results"], {
            "time": [0.0, 60.0, 120.0], "S1": [10.0 * math.exp(-0.1 * i) for i in range(3)]})
        self.assertEqual(
            set(document["verification"]),
            {"admissible", "cross_engine", "finite", "notes", "passed", "ran", "reproduces_card"})
        self.assertEqual({k: document["verification"][k] for k in
                          ("admissible", "cross_engine", "finite", "notes", "passed", "ran")},
                         {"admissible": {}, "cross_engine": None, "finite": True, "notes": [],
                          "passed": True, "ran": True})
        self.assertEqual(self.host.polls, 1)
        self.assertEqual(self.last_call()["model"], TEXT + "\n")
        json.dumps(document, allow_nan=False)

    def test_a_call_outside_any_call_runs_without_a_host(self):
        document = self.service.simulate(
            {"request": support.sbml(observables=["S1"], duration=60, interval=60),
             "model_text": TEXT})
        self.assertTrue(document["verification"]["passed"])

    def test_settings_replace_the_librarys_field(self):
        document = self.run_call(support.sbml(duration=120, interval=60))
        self.assertEqual(set(document), {"engine", "results", "settings", "verification"})
        self.assertNotIn("trace", support.keys_below(document))
        self.assertEqual(document["settings"], {
            "cross_engine": None, "duration": 120.0, "engine": "tellurium", "interval": 60.0,
            "model_kind": "sbml", "observables": None, "parameters": {}})
        request = support.sbml(duration=120, interval=60, observables=["S1", "S2"],
                               parameters={"k": 0.5}, engine="stub-second",
                               cross_engine="tellurium")
        self.service = Service(None, clash=adapter.EngineClash())  # another process's record
        self.assertEqual(self.run_call(request)["settings"], {
            "cross_engine": "tellurium", "duration": 120.0, "engine": "stub-second",
            "interval": 60.0, "model_kind": "sbml", "observables": ["S1", "S2"],
            "parameters": {"k": 0.5}})

    def test_the_model_kind_of_the_settings_is_the_requests(self):
        document = self.run_call(support.antimony(duration=60, interval=60, observables=["S1"]))
        self.assertEqual(document["settings"]["model_kind"], "antimony")
        document = self.run_call(support.curated(duration=60, interval=60))
        self.assertEqual(document["settings"]["model_kind"], "curated")
        self.assertEqual(document["settings"]["observables"], None)

    def test_no_wall_clock(self):
        request = support.sbml(observables=["S1"], duration=120, interval=60)
        first = self.run_call(request)
        self.assertNotIn("wall_s", support.keys_below(first))
        second = self.run_call(request)
        self.assertEqual(json.dumps(first, sort_keys=True), json.dumps(second, sort_keys=True))

    def test_non_finite_values_are_null(self):
        document = self.run_call(support.sbml(
            observables=["nan", "inf", "scalars", "S1"], duration=120, interval=60))
        results = document["results"]
        self.assertEqual(results["nan"], [None, None, None])
        self.assertEqual(results["inf"], [None, 1.0, 1.0])
        self.assertEqual(results["scalars"], [0.5, 0.5, 0.5])
        self.assertFalse(document["verification"]["finite"])
        self.assertFalse(document["verification"]["passed"])
        json.dumps(document, allow_nan=False)

    def test_a_value_that_is_not_finite_is_still_a_value_when_finite_is_not_asked(self):
        document = self.run_call(support.sbml(
            observables=["nan"], verify=["ran"], duration=60, interval=60))
        self.assertEqual(document["results"]["nan"], [None, None])
        self.assertTrue(document["verification"]["finite"])
        self.assertTrue(document["verification"]["passed"])

    def test_a_difference_that_is_not_a_number_is_null(self):
        document = self.run_call(
            support.sbml(observables=["S1"], duration=60, interval=60, cross_engine="stub-second"),
            text=TEXT + " CROSS_NAN")
        cross = document["verification"]["cross_engine"]
        self.assertIsNone(cross["max_rel_diff"])
        self.assertFalse(cross["within_tolerance"])
        self.assertFalse(document["verification"]["passed"])
        json.dumps(document, allow_nan=False)

    def test_a_cross_engine_check(self):
        request = support.sbml(observables=["S1"], duration=60, interval=60,
                               cross_engine="stub-second", tolerance=0.5)
        document = self.run_call(request)
        self.assertEqual(document["verification"]["cross_engine"], {
            "compared": self.COMPARED, "engine": "stub-second", "max_rel_diff": 0.25,
            "within_tolerance": True})
        self.assertTrue(document["verification"]["passed"])
        self.assertEqual(self.last_call()["kwargs"]["cross_engine"], "stub-second")
        request["tolerance"] = 0.1
        document = self.run_call(request)
        self.assertFalse(document["verification"]["cross_engine"]["within_tolerance"])
        self.assertFalse(document["verification"]["passed"])

    def test_compared_is_what_the_library_reports(self):
        document = self.run_call(support.sbml(
            observables=["S1"], duration=60, interval=60, cross_engine="stub-second"))
        compared = document["verification"]["cross_engine"]["compared"]
        self.assertEqual(compared, self.COMPARED)

    def test_cross_engine_equal_to_engine_is_a_note(self):
        for request in (support.sbml(engine="tellurium", cross_engine="tellurium"),
                        support.sbml(cross_engine="tellurium")):
            document = self.run_call(dict(request, observables=["S1"], duration=60, interval=60))
            verification = document["verification"]
            self.assertEqual(verification["notes"], [EQUAL_NOTE])
            self.assertIsNone(verification["cross_engine"])
            self.assertFalse(verification["passed"])
            self.assertTrue(verification["ran"])
            self.assertNotIn("cross_engine", self.last_call()["kwargs"])
            self.assertEqual(document["settings"]["cross_engine"], "tellurium")
            self.assertEqual(document["results"]["time"], [0.0, 60.0])

    def test_cross_engine_equal_to_the_other_engine_names_the_engine(self):
        document = self.run_call(support.sbml(
            engine="stub-second", cross_engine="stub-second", observables=["S1"], duration=60,
            interval=60))
        self.assertEqual(document["verification"]["notes"], [
            "cross-engine check (stub-second) could not run: cross engine equals primary engine "
            "(stub-second), so it is not an independent check"])

    def test_cross_engine_on_curated_passes_through(self):
        document = self.run_call(
            support.curated(duration=60, interval=60, cross_engine="stub-second"), text=None)
        self.assertEqual(self.last_call()["kwargs"]["cross_engine"], "stub-second")
        self.assertEqual(document["verification"]["cross_engine"]["engine"], "stub-second")

    def test_cross_error_moves_to_notes(self):
        document = self.run_call(
            support.sbml(observables=["S1"], duration=60, interval=60, cross_engine="stub-second"),
            text=TEXT + " CROSS_FAIL")
        verification = document["verification"]
        self.assertEqual(verification["notes"], [FAILED_NOTE])
        self.assertIsNone(verification["cross_engine"])
        self.assertFalse(verification["passed"])
        self.assertTrue(verification["ran"])
        self.assertTrue(verification["finite"])
        self.assertEqual(set(document["results"]), {"time", "S1"})
        self.assertNotIn("_cross_error", support.keys_below(document))

    def test_finite_is_checked_by_the_adapter(self):
        self.run_call(support.sbml(observables=["S1"], duration=60, interval=60))
        self.assertEqual(self.last_call()["kwargs"]["verify"], ("ran", "admissible"))

    def test_admissible_holds_only_the_bounds_the_request_names(self):
        request = support.sbml(observables=["MAP", "S1"], duration=60, interval=60)
        verification = self.run_call(request)["verification"]
        # The library's own default bounds are not part of the service.
        self.assertEqual(verification["admissible"], {})
        self.assertTrue(verification["passed"])
        request["bounds"] = {"S1": [0, None], "MAP": [0, 300], "other": [0, 1]}
        verification = self.run_call(request)["verification"]
        self.assertEqual(verification["admissible"], {"MAP": False, "S1": True})
        self.assertFalse(verification["passed"])
        request["bounds"] = {"MAP": [0, None]}
        verification = self.run_call(request)["verification"]
        self.assertEqual(verification["admissible"], {"MAP": True})
        self.assertTrue(verification["passed"])

    def test_admissible_is_null_when_it_was_not_asked(self):
        verification = self.run_call(support.sbml(
            observables=["S1"], verify=["ran", "finite"], bounds={"S1": [0, 1]}, duration=60,
            interval=60))["verification"]
        self.assertIsNone(verification["admissible"])
        self.assertTrue(verification["passed"])

    def test_nothing_ran_without_observables(self):
        document = self.run_call(support.sbml(duration=120, interval=60))
        self.assertEqual(document["results"], {"time": [0.0, 60.0, 120.0]})
        self.assertFalse(document["verification"]["ran"])
        self.assertFalse(document["verification"]["passed"])

    def test_no_values_for_an_observable_is_null(self):
        document = self.run_call(
            support.sbml(observables=["empty", "S1"], duration=60, interval=60))
        self.assertIsNone(document["results"]["empty"])
        self.assertTrue(document["verification"]["ran"])
        self.assertTrue(document["verification"]["passed"])

    def test_the_card_report_is_the_librarys(self):
        document = self.run_call(support.curated(duration=60, interval=60))
        self.assertEqual(document["verification"]["reproduces_card"], self.CARD)

    # the order of work ---------------------------------------------------------------------

    def test_cancel_before_run(self):
        host = support.FakeHost(cancel=True)
        with self.assertRaises(Cancelled) as caught:
            self.run_call(support.sbml(observables=["S1"]), host=host)
        self.assertEqual(caught.exception.code, Status.CANCELLED)
        self.assertEqual(host.polls, 1)
        self.assertEqual(self.contract.CALLS, [])
        self.assertIsNone(self.clash.engine)

    def test_one_poll_for_a_call_that_passes_the_checks(self):
        self.run_call(support.sbml(observables=["S1"], duration=60, interval=60))
        self.assertEqual(self.host.polls, 1)

    def test_a_refused_request_is_not_polled_and_never_reaches_the_library(self):
        for request, reason in ((support.sbml(engine="stub-bound"), "engine-not-applicable"),
                                (support.sbml(engine="no-such"), "engine-not-installed"),
                                (support.sbml(cross_engine="no-such"), "engine-not-installed"),
                                (support.sbml(engine="stub-second", cross_engine="stub-bound"),
                                 "engine-not-applicable")):
            error = self.failure(request, Status.UNSUPPORTED)
            self.assertEqual(error.details["reason"], reason)
        self.assertEqual(self.host.polls, 0)
        self.assertEqual(self.contract.CALLS, [])
        self.assertIsNone(self.clash.engine)

    def test_curated_needs_models_db(self):
        self.library.models_db.AVAILABLE = False
        service = Service(None, clash=self.clash)
        with support.in_call(self.host):
            with self.assertRaises(Error) as caught:
                service.simulate({"request": support.curated(), "model_text": None})
        error = caught.exception
        self.assertEqual(error.code, Status.UNSUPPORTED)
        self.assertEqual(error.details, {"reason": "model-kind", "pointer": "/model/kind",
                                         "model_kinds": service.describe(None)["model_kinds"]})
        self.assertEqual(self.host.polls, 0)

    def test_a_request_the_library_cannot_take_is_unsupported(self):
        with mock.patch.object(self.contract, "SimulationRequest",
                               self.reduced_request("tolerance")):
            error = self.failure(support.sbml(tolerance=0.1), Status.UNSUPPORTED)
        self.assertEqual(error.details, {"reason": "member", "pointer": "/tolerance"})
        self.assertEqual((self.host.polls, self.contract.CALLS), (0, []))

    def test_clash_recorded_after_gating_only(self):
        self.failure(support.sbml(engine="stub-bound"), Status.UNSUPPORTED)
        self.assertIsNone(self.clash.engine)
        self.run_call(support.sbml(engine="stub-second", observables=["S1"]))
        self.assertEqual(self.clash.engine, "stub-second")
        error = self.failure(support.sbml(observables=["S1"]), Status.INVALID_STATE)
        self.assertEqual(error.details, {"reason": "engine-clash", "engine": "tellurium",
                                         "engine_in_use": "stub-second"})
        self.assertEqual(len(self.contract.CALLS), 1)

    def test_a_cancelled_request_records_nothing(self):
        host = support.FakeHost(cancel=True)
        with self.assertRaises(Cancelled):
            self.run_call(support.sbml(engine="stub-second", observables=["S1"]), host=host)
        self.assertIsNone(self.clash.engine)

    def test_clash_comes_after_the_poll(self):
        self.run_call(support.sbml(observables=["S1"]))
        host = support.FakeHost(cancel=True)
        with self.assertRaises(Cancelled):
            self.run_call(support.sbml(engine="stub-second", observables=["S1"]), host=host)
        self.assertEqual(host.polls, 1)
        host = support.FakeHost()
        self.failure(support.sbml(engine="stub-second", observables=["S1"]), Status.INVALID_STATE,
                     host=host)
        self.assertEqual(host.polls, 1)

    def test_an_engine_used_only_as_cross_engine_is_not_recorded(self):
        self.run_call(support.sbml(observables=["S1"], duration=60, interval=60,
                                   cross_engine="stub-second"))
        self.assertEqual(self.clash.engine, "tellurium")
        self.failure(support.sbml(engine="stub-second", observables=["S1"]), Status.INVALID_STATE)

    def test_antimony_counts_tellurium(self):
        request = support.antimony(engine="stub-second", observables=["S1"])
        error = self.failure(request, Status.INVALID_STATE, text="S1 -> ; k1*S1")
        self.assertEqual(error.details, {"reason": "engine-clash", "engine": "stub-second",
                                         "engine_in_use": "tellurium"})
        self.assertEqual(self.host.polls, 1)
        self.assertEqual(self.contract.CALLS, [])
        self.assertIsNone(self.clash.engine)
        self.run_call(support.antimony(observables=["S1"], duration=60, interval=60),
                      text="S1 -> ; k1*S1")
        self.assertEqual(self.clash.engine, "tellurium")
        self.assertEqual(self.last_call()["kwargs"]["model_format"], "antimony")
        self.assertEqual(self.last_call()["model"], "S1 -> ; k1*S1\n")
        error = self.failure(support.sbml(engine="stub-second", observables=["S1"]),
                             Status.INVALID_STATE)
        self.assertEqual(error.details["engine_in_use"], "tellurium")

    def test_a_curated_model_counts_tellurium(self):
        # The card's Antimony text is translated with tellurium in this process.
        request = support.curated(engine="stub-second", duration=60, interval=60)
        error = self.failure(request, Status.INVALID_STATE, text=None)
        self.assertEqual(error.details, {"reason": "engine-clash", "engine": "stub-second",
                                         "engine_in_use": "tellurium"})
        self.assertIn("isolation: process", error.message)
        self.assertEqual(self.host.polls, 1)
        self.assertEqual(self.contract.CALLS, [])
        self.assertIsNone(self.clash.engine)
        self.run_call(support.curated(duration=60, interval=60), text=None)
        self.assertEqual(self.clash.engine, "tellurium")

    def test_a_failed_run_keeps_the_engine_recorded(self):
        self.failure(support.sbml(observables=["S1"]), Status.DATA_INVALID,
                     text=TEXT + " RAISE_VALUE")
        self.assertEqual(self.clash.engine, "tellurium")

    # the library's failures ----------------------------------------------------------------

    def test_library_exception_is_data_invalid(self):
        error = self.failure(support.sbml(observables=["S1"]), Status.DATA_INVALID,
                             text=TEXT + " RAISE_VALUE")
        self.assertEqual(error.details, {"engine_error": "the stub refuses this model"})
        error = self.failure(support.sbml(observables=["S1"]), Status.DATA_INVALID,
                             text=TEXT + " RAISE_RUNTIME")
        self.assertEqual(error.details, {"engine_error": "the stub engine failed"})

    def test_a_bare_exception_of_the_library_is_data_invalid(self):
        # An Antimony text that does not parse: tellurium raises a bare Exception.
        error = self.failure(support.antimony(observables=["S1"]), Status.DATA_INVALID,
                             text="S1 -> RAISE_BARE")
        self.assertEqual(error.details,
                         {"engine_error": "Antimony: Error in model string, line 1: syntax error"})

    def test_an_exception_of_the_adapters_own_code_is_internal(self):
        for exception in (ValueError("a defect"), KeyError("a defect"), Exception("a defect")):
            with mock.patch.object(adapter, "result_document", side_effect=exception):
                error = self.failure(support.sbml(observables=["S1"]), Status.INTERNAL)
            self.assertIn("traceback", error.details)
            self.assertIn("a defect", error.details["engine_error"])
        self.contract.CALLS.clear()
        with mock.patch.object(adapter, "call_arguments", side_effect=KeyError("a defect")):
            self.failure(support.sbml(observables=["S1"]), Status.INTERNAL)
        self.assertEqual(self.contract.CALLS, [])
        with mock.patch.object(adapter, "check_supported", side_effect=ValueError("a defect")):
            self.failure(support.sbml(observables=["S1"]), Status.INTERNAL)

    def test_library_bug_is_internal(self):
        error = self.failure(support.sbml(observables=["S1"]), Status.INTERNAL,
                             text=TEXT + " RAISE_TYPE")
        self.assertEqual(error.details["engine_error"], "the stub has a bug")
        self.assertTrue(error.details["traceback"][-1].startswith("TypeError"))

    def test_memory_error_is_resource_exhausted_in_a_call(self):
        error = self.failure(support.sbml(observables=["S1"]), Status.RESOURCE_EXHAUSTED,
                             text=TEXT + " RAISE_MEMORY")
        self.assertIn("ran out of memory", error.details["engine_error"])

    def test_unknown_slug_is_data_invalid_before_the_engine_is_recorded(self):
        error = self.failure(support.curated("no-such-card"), Status.DATA_INVALID, text=None)
        self.assertIn("no-such-card", error.details["engine_error"])
        self.assertIsNone(self.clash.engine)
        self.assertEqual(self.contract.CALLS, [])

    def test_a_scenario_reaches_the_library(self):
        self.run_call(support.curated(scenario="s1", duration=60, interval=60), text=None)
        self.assertEqual(self.last_call()["scenario"], "s1")
        self.assertEqual(self.last_call()["model"], "stub-card")

    # logging -------------------------------------------------------------------------------

    def test_a_call_logs_a_debug_record(self):
        self.run_call(support.sbml(observables=["S1"], duration=120, interval=60))
        self.assertEqual(len(self.host.records), 1)
        level, message = self.host.records[0]
        self.assertEqual(level, int(LogLevel.DEBUG))
        for part in ("sbml", "tellurium", "3 points"):
            self.assertIn(part, message)

    def test_a_refused_request_logs_nothing(self):
        self.failure(support.sbml(engine="stub-bound"), Status.UNSUPPORTED)
        self.assertEqual(self.host.records, [])

    def test_the_process_record_is_the_default(self):
        self.assertIs(Service(None).clash, adapter.PROCESS_CLASH)

    # The SBML text, read with libsbml --------------------------------------------------------

    def test_comp_in_any_form_is_refused_before_the_library(self):
        # An SBML document that declares comp, required or not and in any level, can name other
        # documents by URI or path: refused, after the one poll and before the engine is recorded.
        for text in (COMP_REQUIRED, COMP_NOT_REQUIRED, COMP_LEVEL_2):
            host = support.FakeHost()
            error = self.failure(support.sbml(observables=["S1"]), Status.DATA_INVALID, text=text,
                                 host=host)
            self.assertEqual(error.details, {"reason": "model", "rule": "comp", "package": COMP})
            self.assertIn(COMP, error.message)
            self.assertEqual(host.polls, 1)
        self.assertEqual(self.contract.CALLS, [])
        self.assertIsNone(self.clash.engine)

    def test_a_required_package_is_refused_before_the_library(self):
        error = self.failure(support.sbml(observables=["S1"]), Status.DATA_INVALID,
                             text=FBC_REQUIRED)
        self.assertEqual(error.details, {"reason": "model", "rule": "package", "package": FBC})
        self.assertEqual(self.contract.CALLS, [])
        self.assertIsNone(self.clash.engine)
        # A package the document does not require is ignored, as SBML allows; packages exist in
        # Level 3 only.
        for text in (FBC_NOT_REQUIRED, LEVEL_2_REQUIRED):
            self.run_call(support.sbml(observables=["S1"], duration=60, interval=60), text=text)
            self.assertEqual(self.last_call()["model"], text + "\n")

    def test_the_document_is_read_from_its_first_markup(self):
        # libsbml reads the document without the byte order mark and the white space before it,
        # which an XML reader would skip; the library still gets the text as it is.
        libsbml = importlib.import_module("libsbml")
        text = "\ufeff \r\n\t" + COMP_REQUIRED
        error = self.failure(support.sbml(observables=["S1"]), Status.DATA_INVALID, text=text)
        self.assertEqual(error.details["rule"], "comp")
        self.assertEqual(libsbml.READ[-1], COMP_REQUIRED)
        plain = "\ufeff\n" + TEXT
        self.run_call(support.sbml(observables=["S1"], duration=60, interval=60), text=plain)
        self.assertEqual(self.last_call()["model"], plain)

    def test_only_sbml_text_is_read_with_libsbml(self):
        libsbml = importlib.import_module("libsbml")
        read = len(libsbml.READ)
        self.run_call(support.antimony(observables=["S1"], duration=60, interval=60),
                      text="S1 -> ; k1*S1")
        self.run_call(support.curated(duration=60, interval=60), text=None)
        self.assertEqual(len(libsbml.READ), read)

    def test_without_libsbml_every_sbml_text_is_unsupported(self):
        # Without libsbml the provider cannot check an SBML text: it refuses every one rather than
        # pass it unchecked, before the poll; the other kinds still run.
        with mock.patch.dict(sys.modules, {"libsbml": None}):
            service = Service(None, clash=self.clash)
        for text in (TEXT, COMP_REQUIRED):
            with support.in_call(self.host):
                with self.assertRaises(Error) as caught:
                    service.simulate({"request": support.sbml(observables=["S1"]),
                                      "model_text": text})
            self.assertEqual(caught.exception.code, Status.UNSUPPORTED)
            self.assertEqual(caught.exception.details, {"reason": "model-check"})
            self.assertIn("libsbml", caught.exception.message)
        self.assertEqual((self.host.polls, self.contract.CALLS), (0, []))
        self.assertIsNone(self.clash.engine)
        with support.in_call(self.host):
            service.simulate({"request": support.antimony(observables=["S1"], duration=60,
                                                          interval=60),
                              "model_text": "S1 -> ; k1*S1"})
        self.assertEqual(len(self.contract.CALLS), 1)

    # Cancellation and the lock ----------------------------------------------------------------

    def test_a_call_that_waits_for_the_lock_polls_after_it(self):
        # A call queued behind a simulation polls once, when it holds the lock: a cancellation
        # that arrives while it waits ends it before the engine.
        entered, release = threading.Event(), threading.Event()
        original = self.contract.simulate

        def blocking(model, **kwargs):
            entered.set()
            release.wait(10)
            return original(model, **kwargs)

        first_host = support.FakeHost()
        waiting_host = support.FakeHost()
        outcome = {}

        def first():
            with support.in_call(first_host):
                outcome["first"] = self.service.simulate(
                    {"request": support.sbml(observables=["S1"], duration=60, interval=60),
                     "model_text": TEXT})

        def waiting():
            try:
                with support.in_call(waiting_host):
                    outcome["waiting"] = self.service.simulate(
                        {"request": support.sbml(observables=["S1"], duration=60, interval=60),
                         "model_text": TEXT})
            except Cancelled as cancelled:
                outcome["waiting"] = cancelled

        with mock.patch.object(self.contract, "simulate", blocking):
            threads = [threading.Thread(target=first)]
            threads[0].start()
            self.assertTrue(entered.wait(10))
            threads.append(threading.Thread(target=waiting))
            threads[1].start()
            threads[1].join(0.2)  # long enough to reach the lock, which the first call holds
            waiting_host.cancel = True
            release.set()
            for thread in threads:
                thread.join(10)
        self.assertIn("results", outcome["first"])
        self.assertIsInstance(outcome["waiting"], Cancelled)
        self.assertEqual((first_host.polls, waiting_host.polls), (1, 1))
        self.assertEqual(len(self.contract.CALLS), 1)


class OldShape:
    """The older library shape, and what its results hold."""

    SHAPE = "old"
    COMPARED = None
    CARD = None


class OldShapeTests(OldShape):
    """What only the older library shape does."""

    def test_the_runner_table_names_the_sbml_engines(self):
        with mock.patch.object(self.contract, "_RUNNERS", {"tellurium": object()}):
            description = adapter.describe_document(self.library)
        self.assertEqual(description["sbml_engines"], ["tellurium"])
        self.assertEqual(description["engines"], ["stub-bound", "stub-second", "tellurium"])

    def test_without_a_runner_table_the_sbml_engines_are_not_known(self):
        del self.contract._RUNNERS
        description = adapter.describe_document(self.library)
        self.assertIsNone(description["sbml_engines"])
        self.assertEqual(description["engines"], ["stub-bound", "stub-second", "tellurium"])
        self.assertEqual(description["default_engine"], "tellurium")
        # Nothing says an engine does not apply, so every installed one passes the gate.
        adapter.gate_engine(self.library, "stub-bound", description=description)
        self.refusal(
            lambda: adapter.gate_engine(self.library, "no-such", description=description),
            Status.UNSUPPORTED)

    def test_the_failed_cross_engine_string_never_reaches_the_results(self):
        document = adapter.result_document(
            self.library,
            self.result({"time": [0.0, 1.0], "a": [1.0, 2.0], "_cross_error": "it failed"}),
            support.sbml(observables=["a"], cross_engine="stub-second"), self.description)
        self.assertEqual(set(document["results"]), {"time", "a"})
        self.assertEqual(document["verification"]["notes"],
                         ["cross-engine check (stub-second) could not run: it failed"])
        self.assertFalse(document["verification"]["passed"])
        self.assertTrue(document["verification"]["ran"])

    def test_an_observable_named_like_the_error_key_is_an_observable(self):
        document = adapter.result_document(
            self.library, self.result({"time": [0.0, 1.0], "_cross_error": [1.0, 2.0]}),
            support.sbml(observables=["_cross_error"]), self.description)
        self.assertEqual(document["results"]["_cross_error"], [1.0, 2.0])
        self.assertEqual(document["verification"]["notes"], [])


class NewShape:
    """The newer library shape, and what its results hold."""

    SHAPE = "new"
    COMPARED = ["S1"]
    CARD = {"passed": True, "converged": True, "max_rel_change": 0.0, "checks": []}


class NewShapeTests(NewShape):
    """What only the newer library shape does."""

    def test_applicable_engines_name_the_sbml_engines(self):
        with mock.patch.object(self.engines, "applicable_engines", lambda kind: ["tellurium"]):
            description = adapter.describe_document(self.library)
        self.assertEqual(description["sbml_engines"], ["tellurium"])

    def test_engines_hold_the_sbml_engines_that_are_not_registered(self):
        with mock.patch.object(self.engines, "applicable_engines",
                               lambda kind: ["tellurium", "extra"]):
            description = adapter.describe_document(self.library)
        self.assertEqual(description["engines"],
                         ["extra", "stub-bound", "stub-second", "tellurium"])
        self.assertEqual(description["sbml_engines"], ["extra", "tellurium"])

    def test_without_a_capability_table_the_sbml_engines_are_not_known(self):
        del self.engines.applicable_engines
        description = adapter.describe_document(self.library)
        self.assertIsNone(description["sbml_engines"])
        self.assertEqual(description["engines"], ["stub-bound", "stub-second", "tellurium"])

    def test_an_engine_that_is_known_and_not_installed(self):
        self.refusal(
            lambda: adapter.gate_engine(self.library, "stub-absent", description=self.description),
            Status.UNSUPPORTED,
            {"reason": "engine-not-installed", "pointer": "/engine", "engine": "stub-absent"})

    def test_the_capability_table_decides_without_a_description(self):
        self.refusal(lambda: adapter.gate_engine(self.library, "stub-bound"),
                     Status.UNSUPPORTED,
                     {"reason": "engine-not-applicable", "pointer": "/engine",
                      "engine": "stub-bound"})
        adapter.gate_engine(self.library, "stub-second")

    def test_a_failing_card_fails_the_result(self):
        document = adapter.result_document(
            self.library,
            self.result({"time": [0.0, 1.0], "a": [1.0, 2.0]},
                        reproduces_card={"passed": False, "converged": False,
                                         "max_rel_change": math.nan, "checks": []}),
            support.sbml(observables=["a"]), self.description)
        verification = document["verification"]
        self.assertEqual(verification["reproduces_card"],
                         {"passed": False, "converged": False, "max_rel_change": None,
                          "checks": []})
        self.assertFalse(verification["passed"])

    def test_the_librarys_note_of_a_failed_check_is_not_repeated(self):
        document = adapter.result_document(
            self.library,
            self.result({"time": [0.0, 1.0], "a": [1.0, 2.0]}, passed=False,
                        notes=["cross-engine check (stub-second) could not run: it failed"]),
            support.sbml(observables=["a"], cross_engine="stub-second"), self.description)
        self.assertEqual(document["verification"]["notes"],
                         ["cross-engine check (stub-second) could not run: it failed"])
        self.assertFalse(document["verification"]["passed"])


class AdapterOldTest(OldShapeTests, AdapterCase, unittest.TestCase):
    pass


class AdapterNewTest(NewShapeTests, AdapterCase, unittest.TestCase):
    pass


class ServiceOldTest(OldShape, ServiceCase, unittest.TestCase):
    pass


class ServiceNewTest(NewShape, ServiceCase, unittest.TestCase):
    pass


class LoadTest(unittest.TestCase):
    def test_the_library_namespace_holds_libsbml(self):
        for shape in support.SHAPES:
            library = support.use_stub(shape)
            self.assertIs(library.libsbml, sys.modules["libsbml"])
            with mock.patch.dict(sys.modules, {"libsbml": None}):
                self.assertIsNone(adapter.load_library().libsbml)


class ImportTest(unittest.TestCase):
    def test_the_adapter_imports_no_library_at_import_time(self):
        support.forget_library()
        saved = {name: module for name, module in sys.modules.items()
                 if name == "praenora_sim_core" or name.startswith("praenora_sim_core.")}

        def restore():
            for name in [n for n in sys.modules
                         if n == "praenora_sim_core" or n.startswith("praenora_sim_core.")]:
                del sys.modules[name]
            sys.modules.update(saved)

        self.addCleanup(restore)
        for name in saved:
            del sys.modules[name]
        importlib.import_module("praenora_sim_core")
        self.assertFalse([n for n in sys.modules if n.startswith("viva_simulation_core")])

    def test_both_shapes_load_one_after_the_other(self):
        old = support.use_stub("old")
        self.assertFalse(hasattr(old.engines, "engine_capability"))
        new = support.use_stub("new")
        self.assertTrue(hasattr(new.engines, "engine_capability"))
        self.assertIsNot(old.contract, new.contract)


if __name__ == "__main__":
    unittest.main()
