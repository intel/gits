; ===================== begin_copyright_notice ============================
;
; Copyright (C) 2023-2026 Intel Corporation
;
; SPDX-License-Identifier: MIT
;
; ===================== end_copyright_notice ==============================

${AUTO_GENERATED_HEADER.replace('//',';')}

; The entry points the ICD loader calls in a layer (cl_loader_layers). They are defined
; in layerCustom.cpp.
EXPORTS
% for cmd in commands:
	${cmd.name}
% endfor
