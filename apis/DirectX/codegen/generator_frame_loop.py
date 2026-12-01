#!/usr/bin/python

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

from generator_helpers import *
from generator_xess_helpers import *


def generate_frame_loop_files(context, out_path):
    additional_context = {
        'is_xess_function': is_xess_function,
        'is_xell_function': is_xell_function,
        'is_xefg_function': is_xefg_function,
        'get_success_return_value': get_success_return_value
    }
    files_to_generate = [
        'commandListRecordingLayerAuto.h',
        'commandListRecordingLayerAuto.cpp',
        'objectCreationLayerAuto.h',
        'objectCreationLayerAuto.cpp',
    ]

    for file_name in files_to_generate:
        generate_file(context | additional_context, file_name, out_path)
