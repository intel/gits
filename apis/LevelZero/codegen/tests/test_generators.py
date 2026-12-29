# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import copy
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path

from spec_fixture import CORE_OBJECTS, build_test_registry

from command_support import resolve_command_support
from generator import summary_lines
from generator_dispatch import UNAVAILABLE_COMMAND_RESULT, generate_dispatch_files
from generator_interceptor import WINDOWS_LIBRARY_NAME, generate_interceptor_files


def def_file_words(text: str) -> list[str]:
    """The words of a module-definition file, without its comments."""
    return [word for line in text.splitlines() if not line.lstrip().startswith(';')
            for word in line.split()]


class GeneratedFilesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_dispatch_files(cls.registry.commands, output)
            generate_interceptor_files(cls.registry.commands, output)
            cls.files = {path.relative_to(output).as_posix(): path.read_bytes()
                         for path in output.rglob('*') if path.is_file()}

    def text(self, name: str) -> str:
        return self.files[name].decode('utf-8')

    def test_file_set(self):
        self.assertEqual(sorted(self.files), [
            'common/dispatch/zeDispatchAuto.cpp', 'common/dispatch/zeDispatchAuto.h',
            'interceptor/interceptorAuto.cpp', 'interceptor/interceptorAuto.def'])

    def test_line_endings_are_crlf(self):
        for name, content in self.files.items():
            with self.subTest(name):
                self.assertNotIn(b'\n', content.replace(b'\r\n', b''))

    def test_dispatch_table_has_every_command(self):
        header = self.text('common/dispatch/zeDispatchAuto.h')
        for command in self.registry.commands:
            with self.subTest(command.name):
                self.assertIn(f'std::atomic<{command.name}Ptr> {command.name}'
                              f'{{&ResolveAndCall_{command.name}}};', header)
        self.assertIn('using zeModuleCreatePtr = ze_result_t(ZE_APICALL*)(ze_context_handle_t, '
                      'const ze_module_desc_t*, ze_module_handle_t*);', header)

    def test_unavailable_commands_fail(self):
        source = self.text('common/dispatch/zeDispatchAuto.cpp')
        self.assertIn(f'return {UNAVAILABLE_COMMAND_RESULT};', source)
        self.assertIn('ze_context_handle_t ZE_APICALL ResolveAndCall_zeDriverGetDefaultContext() '
                      '{', source)
        self.assertIn('return nullptr;', source)
        self.assertIn('return realFunction(hContext, desc, phModule);', source)

    def test_interceptor(self):
        source = self.text('interceptor/interceptorAuto.cpp')
        self.assertIn('ZE_INTERCEPTOR_EXPORT ze_result_t ZE_APICALL zeModuleCreate('
                      'ze_context_handle_t hContext, const ze_module_desc_t* desc, '
                      'ze_module_handle_t* phModule) {', source)
        self.assertIn('GetRecorderWrapper("zetContextActivateMetricGroups")', source)
        exports = def_file_words(self.text('interceptor/interceptorAuto.def'))
        self.assertEqual(exports[:3], ['LIBRARY', WINDOWS_LIBRARY_NAME, 'EXPORTS'])
        self.assertEqual(exports[3:], [command.name for command in self.registry.commands])


class GeneratorErrorTest(unittest.TestCase):
    def test_non_result_command_needs_a_fail_value(self):
        registry = build_test_registry()
        command = registry.command('zeDriverGetDefaultContext')
        registry.commands[registry.commands.index(command)] = replace(command, fail_value=None)
        with tempfile.TemporaryDirectory() as directory, \
                self.assertRaisesRegex(ValueError, 'no value for failure'):
            generate_dispatch_files(registry.commands, Path(directory))

    def test_parameter_named_like_a_thunk_local(self):
        objects = copy.deepcopy(CORE_OBJECTS)
        module_destroy = next(o for o in objects if o.get('name') == 'Destroy')
        module_destroy['params'][0]['name'] = 'realFunction'
        with tempfile.TemporaryDirectory() as directory, \
                self.assertRaisesRegex(ValueError, 'realFunction'):
            generate_dispatch_files(build_test_registry(objects).commands, Path(directory))


class SummaryTest(unittest.TestCase):
    def test_summary_lists_what_is_not_enabled(self):
        registry = build_test_registry()
        capture, structs = resolve_command_support(registry, param_overrides={},
                                                   member_overrides={})
        lines = summary_lines(registry, capture, structs)
        self.assertIn('  ze (core): 8 of 15.', lines)
        self.assertIn('  zet (tools): 1 of 1.', lines)
        self.assertIn('  Not enabled: 1 command with an annotation that cannot be resolved:',
                      lines)
        self.assertIn('    zeModuleCreate (desc: ze_module_desc_t::pInputModule)', lines)
        self.assertEqual(lines[-1], 'Interceptor: 16 trampolines.')


if __name__ == '__main__':
    unittest.main()
