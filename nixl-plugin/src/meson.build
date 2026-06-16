# SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

plugin_blue_cache_deps = [
    doca_common_dep,
    doca_comch_dep,
    doca_dma_dep,
    cuda_dep,
]

blue_cache_sources = files(
    'blue_cache_backend.cpp',
    'blue_cache_plugin.cpp',
    'ctrl_channel.cpp',
    'comch_ctrl.cpp',
    'doca_device_utils.cpp',
)

blue_cache_inc = include_directories('.')

if 'BLUE_CACHE' in static_plugins
    blue_cache_lib = static_library('BLUE_CACHE',
        blue_cache_sources,
        dependencies: [nixl_infra, serdes_interface, plugin_blue_cache_deps, absl_log_dep],
        include_directories: [nixl_inc_dirs, utils_inc_dirs, blue_cache_inc],
        install: true,
        name_prefix: 'libplugin_',
        install_dir: plugin_install_dir)
else
    blue_cache_lib = shared_library('BLUE_CACHE',
        blue_cache_sources,
        dependencies: [nixl_infra, serdes_interface, plugin_blue_cache_deps, absl_log_dep],
        include_directories: [nixl_inc_dirs, utils_inc_dirs, blue_cache_inc],
        install: true,
        cpp_args: ['-fPIC'],
        name_prefix: 'libplugin_',
        install_dir: plugin_install_dir)

    if get_option('buildtype') == 'debug'
        run_command('sh', '-c',
            'echo "BLUE_CACHE=' + blue_cache_lib.full_path() + '" >> ' + plugin_build_dir + '/pluginlist',
            check: true
        )
    endif
endif

blue_cache_backend_interface = declare_dependency(link_with: blue_cache_lib)
