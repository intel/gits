# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / 'apis' / 'LevelZero' / 'codegen'))

from intermediates_creator import SpecificationError  # noqa: E402
from loader_functions import (  # noqa: E402
    LOADER_HEADERS,
    load_loader_functions,
    parse_loader_header,
)

HEADER = """
/// Retrieves the versions.
ZE_DLLEXPORT ze_result_t ZE_APICALL
zelLoaderGetVersions(
   size_t *num_elems,                     //Pointer to num versions to get.
   zel_component_version_t *versions);    //Pointer to array of versions.

ZE_APIEXPORT void ZE_APICALL
zelLoaderContextTeardown();

ZE_DLLEXPORT bool ZE_APICALL
zelCheckIsLoaderInTearDown(void);

/* ZE_DLLEXPORT ze_result_t ZE_APICALL zelCommentedOut(void); */
// ZE_DLLEXPORT ze_result_t ZE_APICALL zelAlsoCommentedOut(void);

ZE_APIEXPORT ze_result_t ZE_APICALL
zelTracerDriverExtensionRegisterCallback(
    zel_tracer_handle_t hTracer,
    const char* functionName,
    zel_pfnDriverExtensionFunctionCb_t pCallback
    );
"""


class ParseLoaderHeaderTest(unittest.TestCase):
    def test_declarations(self):
        functions = parse_loader_header(HEADER)
        self.assertEqual([(f.name, f.return_type) for f in functions], [
            ('zelLoaderGetVersions', 'ze_result_t'),
            ('zelLoaderContextTeardown', 'void'),
            ('zelCheckIsLoaderInTearDown', 'bool'),
            ('zelTracerDriverExtensionRegisterCallback', 'ze_result_t'),
        ])
        self.assertEqual({f.namespace for f in functions}, {'zel'})

    def test_parameters(self):
        functions = {f.name: f for f in parse_loader_header(HEADER)}
        self.assertEqual([p.declaration for p in functions['zelLoaderGetVersions'].params],
                         ['size_t* num_elems', 'zel_component_version_t* versions'])
        self.assertEqual(functions['zelLoaderContextTeardown'].params, [])
        self.assertEqual(functions['zelCheckIsLoaderInTearDown'].params, [])
        self.assertEqual(
            [p.declaration
             for p in functions['zelTracerDriverExtensionRegisterCallback'].params],
            ['zel_tracer_handle_t hTracer', 'const char* functionName',
             'zel_pfnDriverExtensionFunctionCb_t pCallback'])

    def test_unparsable_declaration_is_refused(self):
        with self.assertRaises(SpecificationError):
            parse_loader_header('ZE_DLLEXPORT ze_result_t zelNoCallingConvention(void);')


class LoadLoaderFunctionsTest(unittest.TestCase):
    def write_headers(self, directory: Path, texts: dict[str, str]) -> None:
        for header in LOADER_HEADERS:
            path = directory / header
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(texts.get(header, ''), encoding='utf-8')

    def test_commands_of_the_specification_are_left_out(self):
        with tempfile.TemporaryDirectory() as directory:
            self.write_headers(Path(directory), {
                'loader/ze_loader.h': HEADER,
                'layers/zel_tracing_api.h':
                    'ZE_APIEXPORT ze_result_t ZE_APICALL zeInit(ze_init_flags_t flags);',
            })
            functions = load_loader_functions(Path(directory), {'zeInit'})
        self.assertEqual(len(functions), 4)
        self.assertNotIn('zeInit', [f.name for f in functions])

    def test_function_declared_twice_is_refused(self):
        declaration = 'ZE_APIEXPORT ze_result_t ZE_APICALL zelTwice(void);'
        with tempfile.TemporaryDirectory() as directory, \
                self.assertRaisesRegex(SpecificationError, 'zelTwice'):
            self.write_headers(Path(directory), {'loader/ze_loader.h': declaration,
                                                 'layers/zel_tracing_ddi.h': declaration})
            load_loader_functions(Path(directory), set())


if __name__ == '__main__':
    unittest.main()
