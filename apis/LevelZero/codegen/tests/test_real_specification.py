# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Checks of the generator against the specification metadata of the Level Zero loader this
# repository pins in third_party/dependencies.yaml. Skipped when the dependency has not
# been fetched.

import re
import sys
import tempfile
import unittest
from pathlib import Path

CODEGEN_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(CODEGEN_DIR))

from command_support import (  # noqa: E402
    ArgumentKind,
    HandleRole,
    Length,
    LengthKind,
    resolve_command_support,
)
from generator_dispatch import generate_dispatch_files  # noqa: E402
from generator_interceptor import WINDOWS_LIBRARY_NAME, generate_interceptor_files  # noqa: E402
from intermediates_creator import load_registry  # noqa: E402
from test_generators import def_file_words  # noqa: E402

INPUT_JSON_PATH = (CODEGEN_DIR.parents[2] / 'third_party' / 'level-zero' / 'scripts' /
                   'spec_metadata' / 'input.json')

# Commands that neither the annotations nor annotation_overrides.py describe completely.
# A change to this set is a change of what GITS captures, so it is listed here on purpose.
NOT_ENABLED_COMMANDS = frozenset({
    'zeCommandListAppendHostFunction',
    'zeCommandListAppendLaunchKernelWithArguments',
    'zeCommandListAppendMemoryRangesBarrier',
    'zeCommandListVisitExt',
    'zeDeviceGetCompilerInfoSupported',
    'zeDeviceGetRuntimeRequirements',
    'zeEventQueryKernelTimestampsExt',
    'zeGraphSetDestructionCallbackExt',
    'zeGraphVisitExt',
    'zeKernelGetSourceAttributes',
    'zeRTASBuilderBuildExp',
    'zeRTASBuilderBuildExt',
    'zeRTASBuilderGetBuildPropertiesExp',
    'zeRTASBuilderGetBuildPropertiesExt',
    'zesFabricPortGetMultiPortThroughput',
    'zesFirmwareGetSecurityVersionExp',
    'zetTracerExpCreate',
    'zetTracerExpSetEpilogues',
    'zetTracerExpSetPrologues',
})


@unittest.skipUnless(INPUT_JSON_PATH.is_file(), f'{INPUT_JSON_PATH} has not been fetched')
class RealSpecificationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = load_registry(INPUT_JSON_PATH)
        cls.capture, cls.structs = resolve_command_support(cls.registry)

    def argument(self, command: str, name: str):
        return next(a for a in self.capture[command].arguments if a.name == name)

    def test_namespaces(self):
        self.assertEqual([n.prefix for n in self.registry.namespaces],
                         ['ze', 'zet', 'zes', 'zer'])

    def test_not_enabled_commands(self):
        self.assertEqual({name for name, entry in self.capture.items() if not entry.enabled},
                         NOT_ENABLED_COMMANDS)

    def test_every_extendable_structure_has_a_structure_type(self):
        for struct in self.registry.structs.values():
            if struct.pnext is not None and re.fullmatch(r'z[a-z]*_base_\w+_t',
                                                         struct.name) is None:
                with self.subTest(struct.name):
                    self.assertTrue(struct.stypes)

    def test_structure_types_are_unique(self):
        values = [value for struct in self.registry.structs.values() for value in struct.stypes]
        self.assertEqual(len(values), len(set(values)))

    def test_unified_shared_memory(self):
        self.assertEqual(self.argument('zeMemAllocDevice', 'pptr').kind, ArgumentKind.MEMORY)
        free = self.argument('zeMemFree', 'ptr')
        self.assertEqual((free.kind, free.release), (ArgumentKind.MEMORY, True))
        for name in ('dstptr', 'srcptr'):
            argument = self.argument('zeCommandListAppendMemoryCopy', name)
            self.assertEqual((argument.kind, argument.length),
                             (ArgumentKind.MEMORY, Length(kind=LengthKind.RANGE, count='size')))

    def test_kernel_arguments(self):
        argument = self.argument('zeKernelSetArgumentValue', 'pArgValue')
        self.assertEqual((argument.kind, argument.length.count), (ArgumentKind.BYTES, 'argSize'))
        members = {m.name: m for m in self.structs['ze_module_desc_t'].members}
        self.assertEqual(members['pInputModule'].kind, ArgumentKind.BYTES)
        self.assertEqual((members['pConstants'].kind, members['pConstants'].type),
                         (ArgumentKind.CUSTOM, 'ModuleConstantsArgument'))

    def test_handle_roles(self):
        self.assertEqual(self.argument('zeDriverGet', 'phDrivers').role, HandleRole.GET)
        self.assertEqual(self.argument('zeDeviceGetSubDevices', 'phSubdevices').role,
                         HandleRole.GET)
        self.assertEqual(self.argument('zeContextCreate', 'phContext').role, HandleRole.CREATE)
        self.assertEqual(self.argument('zeContextDestroy', 'hContext').role, HandleRole.RELEASE)
        self.assertEqual(self.argument('zeCommandListAppendMemoryCopy', 'phWaitEvents').role,
                         HandleRole.USE)

    def test_generation(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_dispatch_files(self.registry.commands, output)
            generate_interceptor_files(self.registry.commands, output)
            exports = def_file_words((output / 'interceptor' / 'interceptorAuto.def')
                                     .read_text())
        self.assertEqual(exports[:3], ['LIBRARY', WINDOWS_LIBRARY_NAME, 'EXPORTS'])
        self.assertEqual(exports[3:], [command.name for command in self.registry.commands])


if __name__ == '__main__':
    unittest.main()
