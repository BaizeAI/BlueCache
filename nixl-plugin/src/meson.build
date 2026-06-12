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

plugin_doca_dma_proxy_deps = [
    doca_common_dep,
    doca_comch_dep,
    doca_dma_dep,
    cuda_dep,
]

doca_dma_proxy_sources = files(
    'doca_dma_proxy_backend.cpp',
    'doca_dma_proxy_plugin.cpp',
    'ctrl_channel.cpp',
    'comch_ctrl.cpp',
    'doca_device_utils.cpp',
)

doca_dma_proxy_inc = include_directories('.')

if 'DOCA_DMA_PROXY' in static_plugins
    doca_dma_proxy_lib = static_library('DOCA_DMA_PROXY',
        doca_dma_proxy_sources,
        dependencies: [nixl_infra, serdes_interface, plugin_doca_dma_proxy_deps, absl_log_dep],
        include_directories: [nixl_inc_dirs, utils_inc_dirs, doca_dma_proxy_inc],
        install: true,
        name_prefix: 'libplugin_',
        install_dir: plugin_install_dir)
else
    doca_dma_proxy_lib = shared_library('DOCA_DMA_PROXY',
        doca_dma_proxy_sources,
        dependencies: [nixl_infra, serdes_interface, plugin_doca_dma_proxy_deps, absl_log_dep],
        include_directories: [nixl_inc_dirs, utils_inc_dirs, doca_dma_proxy_inc],
        install: true,
        cpp_args: ['-fPIC'],
        name_prefix: 'libplugin_',
        install_dir: plugin_install_dir)

    if get_option('buildtype') == 'debug'
        run_command('sh', '-c',
            'echo "DOCA_DMA_PROXY=' + doca_dma_proxy_lib.full_path() + '" >> ' + plugin_build_dir + '/pluginlist',
            check: true
        )
    endif
endif

doca_dma_proxy_backend_interface = declare_dependency(link_with: doca_dma_proxy_lib)
