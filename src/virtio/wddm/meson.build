# Copyright 2026 Turing Software, LLC
# SPDX-License-Identifier: MIT

libwddm_ioctl = static_library(
  'wddm_ioctl',
  files('wddm_ioctl.c'),
  include_directories : [inc_include, inc_src, inc_winddk],
  gnu_symbol_visibility : 'hidden',
)

idep_wddm_ioctl = declare_dependency(
  link_with : libwddm_ioctl,
  include_directories : [inc_include, inc_src, inc_winddk],
)
