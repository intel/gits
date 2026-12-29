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
from ddi_tables import ddi_tables
from generator import interceptor_summary_line, summary_lines
from generator_dispatch import UNAVAILABLE_COMMAND_RESULT, generate_dispatch_files
from generator_interceptor import (
    TEARDOWN_RESULT,
    WINDOWS_LIBRARY_NAME,
    generate_interceptor_files,
)
from generator_recorder import MemoryRange, MemoryUse, generated_wrapper_commands, memory_hooks
from loader_functions import parse_loader_header

LOADER_HEADER = """
ZE_DLLEXPORT ze_result_t ZE_APICALL zelLoaderGetVersions(size_t* num_elems,
                                                         zel_component_version_t* versions);
ZE_DLLEXPORT void ZE_APICALL zelLoaderContextTeardown();
ZE_DLLEXPORT bool ZE_APICALL zelCheckIsLoaderInTearDown();
"""


def def_file_words(text: str) -> list[str]:
    """The words of a module-definition file, without its comments."""
    return [word for line in text.splitlines() if not line.lstrip().startswith(';')
            for word in line.split()]


def generate_interceptor(commands, output: Path, loader_header: str = LOADER_HEADER) -> None:
    generate_interceptor_files(commands, parse_loader_header(loader_header),
                               ddi_tables(commands), output)


class GeneratedFilesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_dispatch_files(cls.registry.commands, output)
            generate_interceptor(cls.registry.commands, output)
            cls.files = {path.relative_to(output).as_posix(): path.read_bytes()
                         for path in output.rglob('*') if path.is_file()}

    def text(self, name: str) -> str:
        return self.files[name].decode('utf-8').replace('\r\n', '\n')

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

    def test_interceptor_commands(self):
        source = self.text('interceptor/interceptorAuto.cpp')
        self.assertIn('ZE_INTERCEPTOR_EXPORT ze_result_t ZE_APICALL zeModuleCreate('
                      'ze_context_handle_t hContext, const ze_module_desc_t* desc, '
                      'ze_module_handle_t* phModule) {\n'
                      '  if (gits::levelzero::IsProcessEnding()) {\n'
                      f'    return {TEARDOWN_RESULT};\n', source)
        self.assertIn('GetRecorderWrapper("zetContextActivateMetricGroups")', source)
        self.assertIn('ZE_INTERCEPTOR_EXPORT ze_context_handle_t ZE_APICALL '
                      'zeDriverGetDefaultContext() {\n'
                      '  if (gits::levelzero::IsProcessEnding()) {\n'
                      '    return nullptr;\n', source)

    def test_interceptor_loader_functions(self):
        source = self.text('interceptor/interceptorAuto.cpp')
        self.assertIn('GetRealLoaderFunction("zelLoaderGetVersions")', source)
        self.assertIn('  if (realFunction == nullptr) {\n'
                      f'    return {UNAVAILABLE_COMMAND_RESULT};\n'
                      '  }\n'
                      '  return realFunction(num_elems, versions);\n', source)
        self.assertIn('ZE_INTERCEPTOR_EXPORT void ZE_APICALL zelLoaderContextTeardown() {\n'
                      '  if (gits::levelzero::IsProcessEnding()) {\n'
                      '    return;\n', source)
        self.assertIn('ZE_INTERCEPTOR_EXPORT bool ZE_APICALL zelCheckIsLoaderInTearDown() {\n'
                      '  if (gits::levelzero::IsProcessEnding()) {\n'
                      '    return true;\n', source)
        self.assertIn('  if (realFunction == nullptr) {\n'
                      '    return false;\n', source)

    def test_interceptor_tables(self):
        source = self.text('interceptor/interceptorAuto.cpp')
        self.assertIn('ZE_INTERCEPTOR_EXPORT ze_result_t ZE_APICALL zeGetModuleProcAddrTable('
                      'ze_api_version_t version, ze_module_dditable_t* pDdiTable) {', source)
        self.assertIn('  const ze_result_t result = realFunction(version, pDdiTable);\n'
                      '  if (result != ZE_RESULT_SUCCESS) {\n'
                      '    return result;\n'
                      '  }\n'
                      '  if (version >= ZE_MAKE_VERSION(1, 0)) {\n'
                      '    gits::levelzero::ReplaceTableMember(pDdiTable->pfnCreate, '
                      '&::zeModuleCreate);\n', source)
        self.assertIn('ReplaceTableMember(pDdiTable->pfnInit, &::zeInit);', source)

    def test_export_list(self):
        exports = def_file_words(self.text('interceptor/interceptorAuto.def'))
        self.assertEqual(exports[:3], ['LIBRARY', WINDOWS_LIBRARY_NAME, 'EXPORTS'])
        self.assertEqual(exports[3:],
                         [command.name for command in self.registry.commands] +
                         ['zelLoaderGetVersions', 'zelLoaderContextTeardown',
                          'zelCheckIsLoaderInTearDown', 'zeGetDeviceProcAddrTable',
                          'zeGetModuleProcAddrTable', 'zeGetMemProcAddrTable',
                          'zeGetDriverProcAddrTable', 'zeGetGlobalProcAddrTable',
                          'zetGetContextProcAddrTable'])


class GeneratorErrorTest(unittest.TestCase):
    def test_recorder_needs_the_commands_with_hand_written_wrappers(self):
        with self.assertRaisesRegex(ValueError, 'zeDriverGetExtensionFunctionAddress'):
            generated_wrapper_commands(build_test_registry().commands)

    def test_loader_function_without_values(self):
        with tempfile.TemporaryDirectory() as directory, \
                self.assertRaisesRegex(ValueError, 'zelCount.*LOADER_FUNCTION_VALUES'):
            generate_interceptor(build_test_registry().commands, Path(directory),
                                 'ZE_DLLEXPORT uint32_t ZE_APICALL zelCount();')

    def test_export_named_twice(self):
        with tempfile.TemporaryDirectory() as directory, \
                self.assertRaisesRegex(ValueError, 'Exported more than once: zeInit'):
            generate_interceptor(build_test_registry().commands, Path(directory),
                                 'ZE_DLLEXPORT ze_result_t ZE_APICALL zeInit(uint32_t flags);')

    def test_parameter_named_like_an_interceptor_local(self):
        with tempfile.TemporaryDirectory() as directory, \
                self.assertRaisesRegex(ValueError, 'zelTake.*"wrapper"'):
            generate_interceptor(build_test_registry().commands, Path(directory),
                                 'ZE_DLLEXPORT ze_result_t ZE_APICALL zelTake(void* wrapper);')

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

    def test_interceptor_summary(self):
        registry = build_test_registry()
        self.assertEqual(
            interceptor_summary_line(registry, parse_loader_header(LOADER_HEADER),
                                     ddi_tables(registry.commands)),
            'Interceptor: 16 commands, 3 loader functions and 6 function tables (16 members).')


class MemoryHooksTest(unittest.TestCase):
    def test_appends_capture_before_their_key_and_follow_after_success(self):
        hooks = memory_hooks(uses={
            'copy': MemoryUse(reads=(MemoryRange('src', 'size'),),
                              writes=(MemoryRange('dst', region='dst'),)),
            'launch': MemoryUse(kernels=('&hKernel', '1'), command_list='hList'),
            'graph': MemoryUse(graph='hGraph'),
            'prefetch': MemoryUse(reads=(MemoryRange('ptr'),), signal=None),
        }, hooks={})
        self.assertEqual(hooks['copy'], (
            ('const UsmUse usmUse = UsmUseOf({UsmRange{src, size}}, '
             '{UsmRegionRange(dst, dstRegion, dstPitch, dstSlicePitch)}, {});',
             'const UsmCaptured usmCaptured = CaptureUsmBeforeAppend(submissionMode, usmUse, '
             'hSignalEvent);'),
            ('UsmAppended(hCommandList, usmUse, usmCaptured, hSignalEvent);',)))
        self.assertEqual(hooks['prefetch'][1],
                         ('UsmAppended(hCommandList, usmUse, usmCaptured, nullptr);',))
        self.assertEqual(hooks['prefetch'][0][-1],
                         'const UsmCaptured usmCaptured = CaptureUsmBeforeAppend(submissionMode, '
                         'usmUse, nullptr);')
        self.assertEqual(hooks['launch'][0], (
            'const UsmUse usmUse = UsmUseOf({}, {}, '
            'std::span<const ze_kernel_handle_t>(&hKernel, 1));',
            'const UsmCaptured usmCaptured = CaptureUsmBeforeAppend(submissionMode, usmUse, '
            'hSignalEvent);'))
        self.assertEqual(hooks['launch'][1],
                         ('UsmAppended(hList, usmUse, usmCaptured, hSignalEvent);',))
        self.assertEqual(hooks['graph'][0][0],
                         'const UsmUse usmUse = UsmUseOfGraph(hGraph);')

    def test_waiting_commands_are_sync_points(self):
        hooks = memory_hooks(frozenset({'wait', 'execute', 'zeEventHostSynchronize'}), uses={},
                             hooks={'execute': (('before();',), ('after();',))})
        self.assertEqual(hooks['wait'], ((), ('UsmWaited();',)))
        self.assertEqual(hooks['execute'], (('before();',), ('after();', 'UsmWaited();')))
        self.assertEqual(hooks['zeEventHostSynchronize'], ((), ('UsmWaited(hEvent);',)))

    def test_a_command_has_either_a_use_or_hooks(self):
        with self.assertRaisesRegex(ValueError, 'copy: both'):
            memory_hooks(uses={'copy': MemoryUse(reads=(MemoryRange('src'),))},
                         hooks={'copy': ((), ('after();',))})


if __name__ == '__main__':
    unittest.main()
