#############################################################
#   Sapphire, Pigweed's Bluetooth host stack
#
#   external/pigweed is a shallow submodule of Pigweed, from which this
#   builds pw_bluetooth_sapphire's host library and the Pigweed modules
#   it needs, with Meson rather than Pigweed's GN or Bazel. Its packet
#   layouts are generated from Emboss definitions (pw_bluetooth/). The
#   facades Pigweed leaves to its embedder are filled here: logging and
#   assertions (overrides/), cryptography over OpenSSL (crypto.cpp), and
#   the clock from the C++ library. See drivers/bluetooth.md#building-sapphire.
#
#   Built for the build machine, where Sapphire's and pw_crypto's own
#   tests run.
#############################################################

pigweed_root = src_root / 'external' / 'pigweed'
if not fs.exists(pigweed_root / 'pw_bluetooth_sapphire' / 'host' / 'gap' / 'adapter.cc')
  error(
    'external/pigweed is empty. Populate it with:  git submodule update --init --depth 1 external/pigweed external/emboss external/googletest',
  )
endif
emboss_tool = find_program(src_root / 'tools' / 'emboss.py')

subdir('pw_bluetooth')

sapphire_host = pigweed_root / 'pw_bluetooth_sapphire' / 'host'

# Sapphire's host library, as pw_bluetooth_sapphire/host/*/BUILD.gn lists it: every layer from the
# HCI transport to GAP. Tests and fakes are listed with the tests below.
sapphire_layer_sources = {
  'att': ['packet.cc', 'attribute.cc', 'bearer.cc', 'database.cc', 'error.cc', 'permissions.cc', 'write_queue.cc'],
  'common': [
    'advertising_data.cc',
    'bounded_inspect_list_node.cc',
    'byte_buffer.cc',
    'device_address.cc',
    'device_class.cc',
    'host_error.cc',
    'identifier.cc',
    'log.cc',
    'manufacturer_names.cc',
    'metrics.cc',
    'random.cc',
    'retire_log.cc',
    'slab_allocator.cc',
    'supplement_data.cc',
    'uuid.cc',
    'uuid_string_util.cc',
  ],
  'gap': [
    'gap.cc',
    'peer.cc',
    'peer_metrics.cc',
    'adapter.cc',
    'android_vendor_capabilities.cc',
    'bredr_connection.cc',
    'bredr_connection_manager.cc',
    'bredr_connection_request.cc',
    'bredr_discovery_manager.cc',
    'bredr_interrogator.cc',
    'generic_access_client.cc',
    'identity_resolving_list.cc',
    'legacy_pairing_state.cc',
    'low_energy_address_manager.cc',
    'low_energy_advertising_manager.cc',
    'low_energy_connection.cc',
    'low_energy_connection_handle.cc',
    'low_energy_connection_manager.cc',
    'low_energy_connection_request.cc',
    'low_energy_connector.cc',
    'low_energy_discovery_manager.cc',
    'low_energy_interrogator.cc',
    'pairing_state_manager.cc',
    'peer_cache.cc',
    'periodic_advertising_sync_manager.cc',
    'secure_simple_pairing_state.cc',
    'types.cc',
  ],
  'gatt': [
    'gatt_defs.cc',
    'client.cc',
    'connection.cc',
    'gatt.cc',
    'generic_attribute_service.cc',
    'local_service_manager.cc',
    'remote_characteristic.cc',
    'remote_service.cc',
    'remote_service_manager.cc',
    'server.cc',
    'types.cc',
  ],
  'hci-spec': ['le_connection_parameters.cc', 'util.cc'],
  'hci': [
    'acl_connection.cc',
    'advertising_handle_map.cc',
    'advertising_packet_filter.cc',
    'android_batch_low_energy_scanner.cc',
    'android_extended_low_energy_advertiser.cc',
    'bredr_connection.cc',
    'bredr_connection_request.cc',
    'connection.cc',
    'discovery_filter.cc',
    'extended_low_energy_advertiser.cc',
    'extended_low_energy_scanner.cc',
    'legacy_low_energy_advertiser.cc',
    'legacy_low_energy_scanner.cc',
    'low_energy_advertiser.cc',
    'low_energy_connection.cc',
    'low_energy_connector.cc',
    'low_energy_scanner.cc',
    'periodic_advertising_synchronizer.cc',
    'sco_connection.cc',
    'sequential_command_runner.cc',
  ],
  'iso': [
    'iso_group.cc',
    'iso_group_manager.cc',
    'iso_inbound_packet_assembler.cc',
    'iso_stream.cc',
    'iso_stream_manager.cc',
  ],
  'l2cap': [
    'a2dp_offload_manager.cc',
    'autosniff.cc',
    'basic_mode_rx_engine.cc',
    'basic_mode_tx_engine.cc',
    'bredr_command_handler.cc',
    'bredr_dynamic_channel.cc',
    'bredr_signaling_channel.cc',
    'channel.cc',
    'channel_configuration.cc',
    'channel_manager.cc',
    'command_handler.cc',
    'credit_based_flow_control_rx_engine.cc',
    'credit_based_flow_control_tx_engine.cc',
    'dynamic_channel.cc',
    'dynamic_channel_registry.cc',
    'enhanced_retransmission_mode_engines.cc',
    'enhanced_retransmission_mode_rx_engine.cc',
    'enhanced_retransmission_mode_tx_engine.cc',
    'fcs.cc',
    'fragmenter.cc',
    'le_dynamic_channel.cc',
    'le_signaling_channel.cc',
    'logical_link.cc',
    'low_energy_command_handler.cc',
    'pdu.cc',
    'recombiner.cc',
    'scoped_channel.cc',
    'signaling_channel.cc',
    'types.cc',
  ],
  'sco': ['sco_connection.cc', 'sco_connection_manager.cc'],
  'sdp': [
    'data_element.cc',
    'error.cc',
    'service_record.cc',
    'client.cc',
    'pdu.cc',
    'server.cc',
    'service_discoverer.cc',
  ],
  'sm': [
    'error.cc',
    'packet.cc',
    'types.cc',
    'ecdh_key.cc',
    'pairing_channel.cc',
    'pairing_phase.cc',
    'phase_1.cc',
    'phase_2_legacy.cc',
    'phase_2_secure_connections.cc',
    'phase_3.cc',
    'sc_stage_1_just_works_numeric_comparison.cc',
    'sc_stage_1_passkey.cc',
    'security_manager.cc',
    'security_request_phase.cc',
    'util.cc',
  ],
  'transport': [
    'acl_data_channel.cc',
    'acl_data_packet.cc',
    'command_channel.cc',
    'control_packets.cc',
    'error.cc',
    'iso_data_channel.cc',
    'link_type.cc',
    'sco_data_channel.cc',
    'sco_data_packet.cc',
    'transport.cc',
  ],
}

# Sapphire's sources this tree changes, its tests and fakes among them, each with the patches that
# do it, applied in order into the build directory rather than to the submodule (see
# external/meson.build). Each patch says why at its top.
sapphire_patches = {
  'gap/adapter.cc': files(
    'patches/host-buffer-size.patch',
    'patches/accept-list-adapter.patch',
    'patches/voice-unpaced.patch',
    'patches/controller-phys-adapter.patch',
  ),
  'gap/adapter_test.cc': files(
    'patches/accept-list-adapter-tests.patch',
    'patches/auto-connect-retry-adapter-tests.patch',
    'patches/voice-unpaced-tests.patch',
  ),
  'gap/bredr_connection_manager.cc': files('patches/connection-complete.patch'),
  'gap/bredr_connection_manager_test.cc': files('patches/connection-complete-tests.patch'),
  'gap/bredr_discovery_manager.cc': files('patches/inquiry-cancel.patch'),
  'gap/bredr_discovery_manager_test.cc': files('patches/inquiry-cancel-tests.patch'),
  'gap/low_energy_connection.cc': files('patches/connection-updates.patch'),
  'gap/low_energy_connection_manager.cc': files('patches/auto-connect-retry.patch'),
  'gap/low_energy_connection_manager_test.cc': files(
    'patches/connection-updates-tests.patch',
    'patches/auto-connect-retry-tests.patch',
  ),
  'gap/low_energy_discovery_manager.cc': files('patches/accept-list.patch'),
  'gap/low_energy_discovery_manager_test.cc': files('patches/accept-list-tests.patch'),
  'hci/bredr_connection_request.cc': files('patches/connect-alone.patch'),
  'hci/extended_low_energy_scanner.cc': files('patches/controller-phys-scanner.patch'),
  'hci/low_energy_connector.cc': files('patches/controller-phys-connector.patch'),
  'hci/low_energy_connector_test.cc': files('patches/controller-phys-tests.patch'),
  'testing/fake_controller.cc': files(
    'patches/fake-controller-accept-list.patch',
    'patches/controller-phys-fake.patch',
  ),
  'transport/command_channel.cc': files(
    'patches/inquiry-cancel-complete.patch',
    'patches/connect-before-names.patch',
  ),
  'transport/command_channel_test.cc': files('patches/command-channel-tests.patch'),
  'transport/sco_data_channel.cc': files('patches/voice-transparent.patch'),
  'transport/sco_data_channel_test.cc': files('patches/voice-transparent-tests.patch'),
}
patch_program = find_program('patch')

# Each patched source by its path, as the build writes it.
sapphire_patched = {}
foreach path, patches : sapphire_patches
  name = path.replace('/', '-')
  patched = sapphire_host / path
  step = 0
  foreach patch : patches
    step += 1
    patched = custom_target(
      'sapphire-' + name + '-' + step.to_string(),
      input: [patched, patch],
      output: step == patches.length() ? name : name + '.' + step.to_string(),
      command: [patch_program, '-s', '-o', '@OUTPUT@', '@INPUT0@', '@INPUT1@'],
    )
  endforeach
  sapphire_patched += {path: patched}
endforeach

# Its headers this tree changes, the same way. tools/patch-header.py places each beneath an include
# directory of the build, at the path its includes name, and that directory goes ahead of Sapphire's
# own, so Sapphire's sources and the driver's all see the change. Each patched header is among the
# sources, so it exists before anything including it compiles.
sapphire_header_patches = {
  'gap/public/pw_bluetooth_sapphire/internal/host/gap/low_energy_connection.h': files(
    'patches/low-energy-connection-header.patch',
  ),
  'gap/public/pw_bluetooth_sapphire/internal/host/gap/low_energy_connection_manager.h': files(
    'patches/low-energy-connection-manager-header.patch',
  ),
  'gap/public/pw_bluetooth_sapphire/internal/host/gap/low_energy_discovery_manager.h': files(
    'patches/low-energy-discovery-manager-header.patch',
  ),
  'hci/public/pw_bluetooth_sapphire/internal/host/hci/extended_low_energy_scanner.h': files(
    'patches/extended-low-energy-scanner-header.patch',
  ),
  'hci/public/pw_bluetooth_sapphire/internal/host/hci/low_energy_connector.h': files(
    'patches/low-energy-connector-header.patch',
  ),
  'testing/public/pw_bluetooth_sapphire/internal/host/testing/fake_controller.h': files(
    'patches/fake-controller-header.patch',
  ),
  'transport/public/pw_bluetooth_sapphire/internal/host/transport/command_channel.h': files(
    'patches/command-channel-header.patch',
  ),
  'transport/public/pw_bluetooth_sapphire/internal/host/transport/control_packets.h': files(
    'patches/event-status-header.patch',
  ),
}
# A header newly patched shadows Sapphire's without ninja noticing, since what it recorded of each
# object's headers names Sapphire's, and one no longer patched would stay behind in the directory.
# So the directory is named for the set of patched headers: adding or removing one changes the
# command line of everything compiled against them, which ninja rebuilds.
sapphire_header_set = run_command(
  find_program('python3'),
  '-c',
  'import hashlib, sys; print(hashlib.sha256(" ".join(sorted(sys.argv[1:])).encode()).hexdigest()[:12])',
  sapphire_header_patches.keys(),
  check: true,
).stdout().strip()
sapphire_patched_include = meson.current_build_dir() / 'patched-include-' + sapphire_header_set
patch_header_tool = find_program(src_root / 'tools' / 'patch-header.py')

sapphire_patched_headers = []
sapphire_include_flags = ['-I' + sapphire_patched_include]
foreach path, patch : sapphire_header_patches
  name = path.split('/public/')[1]
  sapphire_patched_headers += custom_target(
    'sapphire-header-' + name.underscorify(),
    input: [sapphire_host / path, patch],
    output: name.underscorify() + '.h',
    command: [
      patch_header_tool,
      '@INPUT0@',
      '@INPUT1@',
      '@OUTPUT@',
      sapphire_patched_include,
      name,
    ],
  )
endforeach
sapphire_sources = [sapphire_patched_headers]
foreach layer, sources : sapphire_layer_sources
  foreach source : sources
    path = layer / source
    sapphire_sources += sapphire_patched.get(path, files(sapphire_host / path))
  endforeach
  sapphire_include_flags += '-I' + sapphire_host / layer / 'public'
endforeach
sapphire_include_flags += [
  '-I' + pigweed_root / 'pw_bluetooth_sapphire' / 'public',
  '-I' + pigweed_root / 'pw_bluetooth_sapphire' / 'lib' / 'cpp-string' / 'public',
  '-I' + pigweed_root / 'pw_bluetooth_sapphire' / 'lib' / 'cpp-type' / 'public',
]

# The Pigweed modules Sapphire reaches, the few with sources it links, and where Sapphire's own
# lib/cpp-string is.
sapphire_pigweed_sources = files(
  pigweed_root / 'pw_allocator' / 'allocator.cc',
  pigweed_root / 'pw_allocator' / 'control_block.cc',
  pigweed_root / 'pw_allocator' / 'deallocator.cc',
  pigweed_root / 'pw_allocator' / 'libc_allocator.cc',
  pigweed_root / 'pw_allocator' / 'managed_ptr.cc',
  pigweed_root / 'pw_async' / 'heap_dispatcher.cc',
  pigweed_root / 'pw_bluetooth_sapphire' / 'lib' / 'cpp-string' / 'string_printf.cc',
  pigweed_root / 'pw_buf' / 'buf.cc',
  pigweed_root / 'pw_containers' / 'intrusive_item.cc',
  pigweed_root / 'pw_intrusive_ptr' / 'ref_counted_base.cc',
  pigweed_root / 'pw_multibuf' / 'v2' / 'generic_multibuf.cc',
  pigweed_root / 'pw_status' / 'status.cc',
  pigweed_root / 'pw_string' / 'format.cc',
  pigweed_root / 'pw_string' / 'string_builder.cc',
  pigweed_root / 'pw_string' / 'type_to_string.cc',
)

pigweed_public_modules = [
  'pw_allocator',
  'pw_assert',
  'pw_assert_log',
  'pw_async',
  'pw_bluetooth',
  'pw_buf',
  'pw_bytes',
  'pw_chrono',
  'pw_chrono_stl',
  'pw_containers',
  'pw_crypto',
  'pw_enum',
  'pw_function',
  'pw_intrusive_ptr',
  'pw_log',
  'pw_multibuf' / 'v2',
  'pw_numeric',
  'pw_polyfill',
  'pw_preprocessor',
  'pw_random',
  'pw_result',
  'pw_span',
  'pw_status',
  'pw_string',
  'pw_toolchain',
]

# Backends ahead of the facades that include them: logging, PW_ASSERT and cryptography from
# overrides/, PW_CHECK through logging (pw_assert_log), and the clock from the C++ library
# (pw_chrono_stl), whose steady_clock reads the monotonic clock on both machines.
sapphire_common_flags = [
  '-I' + meson.current_source_dir() / 'overrides',
  '-I' + pigweed_root / 'pw_assert_log' / 'check_backend_public_overrides',
  '-I' + pigweed_root / 'pw_chrono_stl' / 'clock_public_overrides',
]
foreach module : pigweed_public_modules
  sapphire_common_flags += '-I' + pigweed_root / module / 'public'
endforeach
sapphire_common_flags += sapphire_include_flags + [
  '-I' + pigweed_root / 'third_party' / 'fuchsia' / 'repo' / 'sdk' / 'lib' / 'fit' / 'include',
  '-I' + pigweed_root / 'third_party' / 'fuchsia' / 'repo' / 'sdk' / 'lib' / 'stdcompat' / 'include',
  '-I' + src_root / 'external' / 'emboss',
  '-I' + meson.current_build_dir(),
  # Sapphire keeps callbacks with more state than fit's inline storage holds.
  '-DPW_FUNCTION_ENABLE_DYNAMIC_ALLOCATION=1',
  '-Wno-unused-parameter',
]

sapphire_backend_sources = files('crypto.cpp')

# Sapphire's own tests by layer, and the fakes and fixtures they drive it with, as the same
# BUILD.gn files list them. Each layer's tests are a program of their own, as upstream builds them,
# since layers reuse test suite names.
sapphire_test_support_sources = {
  'gap': ['fake_adapter.cc', 'fake_pairing_delegate.cc'],
  'gatt': ['fake_client.cc', 'fake_layer.cc', 'mock_server.cc'],
  'hci': [
    'fake_bredr_connection.cc',
    'fake_local_address_delegate.cc',
    'fake_low_energy_connection.cc',
    'fake_sco_connection.cc',
  ],
  'l2cap': [
    'fake_channel.cc',
    'fake_channel_test.cc',
    'fake_l2cap.cc',
    'fake_signaling_channel.cc',
    'mock_channel_test.cc',
    'test_packets.cc',
  ],
  'sm': ['test_security_manager.cc'],
  'testing': [
    'inspect_util.cc',
    'parse_args.cc',
    'test_packets.cc',
    'controller_test_double_base.cc',
    'mock_controller.cc',
    'fake_controller.cc',
    'fake_dynamic_channel.cc',
    'fake_gatt_server.cc',
    'fake_l2cap.cc',
    'fake_peer.cc',
    'fake_sdp_server.cc',
    'fake_signaling_server.cc',
  ],
  'transport': ['fake_sco_data_channel.cc', 'mock_acl_data_channel.cc'],
}

sapphire_layer_test_sources = {
  'att': ['attribute_test.cc', 'bearer_test.cc', 'database_test.cc', 'error_test.cc', 'permissions_test.cc'],
  'common': [
    'advertising_data_test.cc',
    'bidirectional_map_test.cc',
    'bounded_inspect_list_node_test.cc',
    'byte_buffer_test.cc',
    'device_address_test.cc',
    'device_class_test.cc',
    'error_test.cc',
    'expiring_set_test.cc',
    'identifier_test.cc',
    'inspectable_test.cc',
    'lru_cache_test.cc',
    'manufacturer_names_test.cc',
    'metrics_test.cc',
    'packet_view_test.cc',
    'pipeline_monitor_test.cc',
    'retire_log_test.cc',
    'slab_allocator_test.cc',
    'supplement_data_test.cc',
    'uuid_test.cc',
    'weak_self_test.cc',
    'windowed_inspect_numeric_property_test.cc',
  ],
  'gap': [
    'adapter_test.cc',
    'android_vendor_capabilities_test.cc',
    'bredr_connection_manager_test.cc',
    'bredr_connection_request_test.cc',
    'bredr_discovery_manager_test.cc',
    'bredr_interrogator_test.cc',
    'fake_pairing_delegate_test.cc',
    'identity_resolving_list_test.cc',
    'legacy_pairing_state_test.cc',
    'low_energy_address_manager_test.cc',
    'low_energy_advertising_manager_test.cc',
    'low_energy_connection_manager_test.cc',
    'low_energy_discovery_manager_test.cc',
    'low_energy_interrogator_test.cc',
    'peer_cache_test.cc',
    'peer_test.cc',
    'periodic_advertising_sync_manager_test.cc',
    'secure_simple_pairing_state_test.cc',
    'types_test.cc',
  ],
  'gatt': [
    'client_test.cc',
    'gatt_test.cc',
    'generic_attribute_service_test.cc',
    'local_service_manager_test.cc',
    'remote_service_manager_test.cc',
    'server_test.cc',
  ],
  'hci-spec': ['le_connection_parameters_test.cc', 'util_test.cc'],
  'hci': [
    'advertising_handle_map_test.cc',
    'advertising_packet_filter_test.cc',
    'android_batch_low_energy_scanner_test.cc',
    'connection_test.cc',
    'discovery_filter_test.cc',
    'extended_low_energy_advertiser_test.cc',
    'extended_low_energy_scanner_test.cc',
    'legacy_low_energy_advertiser_test.cc',
    'legacy_low_energy_scanner_test.cc',
    'low_energy_advertiser_test.cc',
    'low_energy_connector_test.cc',
    'low_energy_multiple_advertising_test.cc',
    'low_energy_scanner_test.cc',
    'periodic_advertising_synchronizer_test.cc',
    'sequential_command_runner_test.cc',
  ],
  'iso': [
    'iso_common_test.cc',
    'iso_group_manager_test.cc',
    'iso_group_test.cc',
    'iso_inbound_packet_assembler_test.cc',
    'iso_stream_manager_test.cc',
    'iso_stream_test.cc',
  ],
  'l2cap': [
    'a2dp_offload_manager_test.cc',
    'basic_mode_rx_engine_test.cc',
    'basic_mode_tx_engine_test.cc',
    'bredr_command_handler_test.cc',
    'bredr_dynamic_channel_test.cc',
    'bredr_signaling_channel_test.cc',
    'channel_configuration_test.cc',
    'channel_manager_test.cc',
    'channel_test.cc',
    'command_handler_test.cc',
    'credit_based_flow_control_rx_engine_test.cc',
    'credit_based_flow_control_tx_engine_test.cc',
    'dynamic_channel_registry_test.cc',
    'enhanced_retransmission_mode_engines_test.cc',
    'enhanced_retransmission_mode_rx_engine_test.cc',
    'enhanced_retransmission_mode_tx_engine_test.cc',
    'fcs_test.cc',
    'fragmenter_test.cc',
    'frame_headers_test.cc',
    'le_dynamic_channel_test.cc',
    'le_signaling_channel_test.cc',
    'logical_link_test.cc',
    'low_energy_command_handler_test.cc',
    'pdu_test.cc',
    'recombiner_test.cc',
    'scoped_channel_test.cc',
    'signaling_channel_test.cc',
    'types_test.cc',
  ],
  'sco': ['sco_connection_manager_test.cc', 'sco_connection_test.cc'],
  'sdp': [
    'client_test.cc',
    'data_element_test.cc',
    'pdu_test.cc',
    'server_test.cc',
    'service_discoverer_test.cc',
    'service_record_test.cc',
  ],
  'sm': [
    'ecdh_key_test.cc',
    'error_test.cc',
    'packet_test.cc',
    'pairing_channel_test.cc',
    'pairing_phase_test.cc',
    'phase_1_test.cc',
    'phase_2_legacy_test.cc',
    'phase_2_secure_connections_test.cc',
    'phase_3_test.cc',
    'sc_stage_1_just_works_numeric_comparison_test.cc',
    'sc_stage_1_passkey_test.cc',
    'security_manager_test.cc',
    'security_request_phase_test.cc',
    'types_test.cc',
    'util_test.cc',
  ],
  'testing': [
    'fake_controller_test.cc',
    'fake_dynamic_channel_test.cc',
    'fake_l2cap_test.cc',
    'fake_sdp_server_test.cc',
    'fake_signaling_server_test.cc',
    'inspect_util_test.cc',
    'parse_args_test.cc',
  ],
  'transport': [
    'acl_data_channel_test.cc',
    'command_channel_test.cc',
    'control_packets_test.cc',
    'iso_data_channel_test.cc',
    'packet_test.cc',
    'sco_data_channel_test.cc',
    'sco_data_packet_test.cc',
    'slab_allocators_test.cc',
    'transport_test.cc',
  ],
}

#############################################################
#   On the build machine
#
#   Sapphire's tests, with GoogleTest from external/googletest and
#   pw_async_basic's fake dispatcher, and pw_crypto's tests of
#   crypto.cpp, which hold the specification's vectors. They need
#   OpenSSL on the build machine: Homebrew's openssl@4 on a Mac, the
#   system's elsewhere. Without it they are left out.
#############################################################

sapphire_native_openssl = ''
brew = find_program('brew', required: false, native: true)
if brew.found()
  prefix = run_command(brew, '--prefix', 'openssl@4', check: false).stdout().strip()
  if prefix != '' and fs.exists(prefix / 'include' / 'openssl' / 'evp.h')
    sapphire_native_openssl = prefix
  endif
elif fs.exists('/usr/include/openssl/evp.h')
  sapphire_native_openssl = '/usr'
endif

if sapphire_native_openssl != ''
  # The build machine's backends: the basic task and fake dispatcher the tests drive, GoogleTest
  # behind pw_unit_test, and its own OpenSSL.
  sapphire_native_flags = ['-std=gnu++23'] + sapphire_common_flags + googletest_flags + [
    '-I' + pigweed_root / 'pw_async_basic' / 'public_overrides',
    '-I' + pigweed_root / 'pw_async_basic' / 'public',
    '-I' + pigweed_root / 'pw_unit_test' / 'googletest_public_overrides',
    '-I' + pigweed_root / 'pw_unit_test' / 'public',
    '-I' + sapphire_native_openssl / 'include',
    # pw_allocator's testing helpers insist on its debug checks.
    '-DPW_ALLOCATOR_HARDENING=PW_ALLOCATOR_HARDENING_DEBUG',
    # Pigweed uses the fixed-width integers and std::memcpy in files that include neither header.
    # libc++'s other headers bring them, and libstdc++'s, which a Linux machine builds with, do not.
    '-include',
    'cstdint',
    '-include',
    'cstring',
  ]
  sapphire_native_link = ['-L' + sapphire_native_openssl / 'lib', '-lcrypto']

  sapphire_native_library = static_library(
    'sapphire-native',
    sapphire_sources + sapphire_pigweed_sources + sapphire_backend_sources + sapphire_emboss_headers + files(
      'log_native.cpp',
      pigweed_root / 'pw_async_basic' / 'fake_dispatcher.cc',
    ),
    cpp_args: sapphire_native_flags,
    native: true,
    build_by_default: false,
  )

  sapphire_test_flags = sapphire_native_flags + [
    '-I' + sapphire_host / 'testing' / 'public',
    '-I' + pigweed_root / 'pw_allocator' / 'block' / 'public',
    '-I' + pigweed_root / 'pw_allocator' / 'bucket' / 'public',
    '-I' + pigweed_root / 'pw_metric' / 'public',
    '-I' + pigweed_root / 'pw_tokenizer' / 'public',
    '-I' + pigweed_root / 'pw_varint' / 'public',
    '-I' + pigweed_root / 'pw_base64' / 'public',
    '-I' + pigweed_root / 'pw_memory' / 'public',
    '-I' + pigweed_root / 'pw_sync_stl' / 'public_overrides',
    '-I' + pigweed_root / 'pw_sync_stl' / 'public',
    '-I' + pigweed_root / 'pw_sync' / 'public',
  ]

  # The fakes, and what pw_allocator's testing helpers link for the one test that uses them.
  sapphire_test_support = files(
    pigweed_root / 'pw_allocator' / 'block' / 'basic.cc',
    pigweed_root / 'pw_allocator' / 'block' / 'contiguous.cc',
    pigweed_root / 'pw_allocator' / 'block' / 'poisonable.cc',
    pigweed_root / 'pw_allocator' / 'block_allocator.cc',
    pigweed_root / 'pw_allocator' / 'fragmentation.cc',
    pigweed_root / 'pw_bytes' / 'alignment.cc',
    pigweed_root / 'pw_metric' / 'metric.cc',
  )
  foreach layer, sources : sapphire_test_support_sources
    foreach source : sources
      path = layer / source
      sapphire_test_support += sapphire_patched.get(path, files(sapphire_host / path))
    endforeach
  endforeach
  sapphire_testing_native_library = static_library(
    'sapphire-testing-native',
    sapphire_test_support + sapphire_emboss_headers + sapphire_patched_headers,
    cpp_args: sapphire_test_flags,
    native: true,
    build_by_default: false,
  )

  sapphire_test_main = files(sapphire_host / 'testing' / 'run_all_unittests.cc')
  if build_machine.system() == 'linux'
    sapphire_test_main += files('nocores_native.cpp')
  endif

  foreach layer, sources : sapphire_layer_test_sources
    layer_sources = []
    foreach source : sources
      path = layer / source
      layer_sources += sapphire_patched.get(path, files(sapphire_host / path))
    endforeach
    layer_test = executable(
      'sapphire-' + layer + '-test',
      layer_sources + sapphire_test_main + sapphire_emboss_headers + sapphire_patched_headers,
      cpp_args: sapphire_test_flags,
      link_with: [sapphire_testing_native_library, sapphire_native_library, googletest_native_library],
      link_args: sapphire_native_link,
      native: true,
      build_by_default: false,
    )
    test('Sapphire ' + layer, layer_test, suite: 'sapphire')
  endforeach

  # The cryptography backend against pw_crypto's own vectors.
  sapphire_crypto_test = executable(
    'sapphire-crypto-test',
    files(
      pigweed_root / 'pw_crypto' / 'aes_test.cc',
      pigweed_root / 'pw_crypto' / 'ecdh_test.cc',
      googletest_root / 'googletest' / 'src' / 'gtest_main.cc',
    ),
    cpp_args: sapphire_native_flags,
    link_with: [sapphire_native_library, googletest_native_library],
    link_args: sapphire_native_link,
    native: true,
    build_by_default: false,
  )
  test('Sapphire cryptography', sapphire_crypto_test, suite: 'sapphire')
endif
