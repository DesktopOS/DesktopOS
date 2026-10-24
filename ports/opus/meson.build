# The library from the unmodified submodule, the floating-point build upstream's Meson build makes
# by default, with its run-time hardening and without the neural network extensions (deep packet
# loss concealment, DRED and OSCE), which upstream leaves off. Upstream's build probes the compiler;
# the answers are written down here instead. See README.md.
opus_root = src_root / 'external' / 'opus'
opus_version = '1.6.1'

# The SIMD code is what the build target has, used without run-time detection: NEON on aarch64,
# and on x86-64, whose baseline here is x86-64-v3, SSE through AVX2. The dot product code is only
# the neural extensions', so nothing needs detecting.
opus_configuration = configuration_data()
opus_configuration.set('OPUS_BUILD', 1)
opus_configuration.set('PACKAGE_VERSION', '"' + opus_version + '"')
opus_configuration.set('VAR_ARRAYS', 1)
opus_configuration.set('HAVE_LRINT', 1)
opus_configuration.set('HAVE_LRINTF', 1)
opus_configuration.set('HAVE_STDINT_H', 1)
opus_configuration.set('ENABLE_HARDENING', 1)
if arch == 'aarch64'
  opus_configuration.set('OPUS_ARM_MAY_HAVE_NEON_INTR', 1)
  opus_configuration.set('OPUS_ARM_PRESUME_NEON_INTR', 1)
  # Upstream's names for AArch64's own NEON intrinsics, whatever the X86 in them says.
  opus_configuration.set('OPUS_X86_MAY_HAVE_AARCH64_NEON_INTR', 1)
  opus_configuration.set('OPUS_X86_PRESUME_AARCH64_NEON_INTR', 1)
else
  foreach extension : ['SSE', 'SSE2', 'SSE4_1', 'AVX2']
    opus_configuration.set('OPUS_X86_MAY_HAVE_' + extension, 1)
    opus_configuration.set('OPUS_X86_PRESUME_' + extension, 1)
  endforeach
endif
opus_config = configure_file(output: 'config.h', configuration: opus_configuration)

opus_include = ['-I' + opus_root / 'include']
opus_sources = files(
  '../../external/opus/celt/bands.c',
  '../../external/opus/celt/celt.c',
  '../../external/opus/celt/celt_encoder.c',
  '../../external/opus/celt/celt_decoder.c',
  '../../external/opus/celt/cwrs.c',
  '../../external/opus/celt/entcode.c',
  '../../external/opus/celt/entdec.c',
  '../../external/opus/celt/entenc.c',
  '../../external/opus/celt/kiss_fft.c',
  '../../external/opus/celt/laplace.c',
  '../../external/opus/celt/mathops.c',
  '../../external/opus/celt/mdct.c',
  '../../external/opus/celt/modes.c',
  '../../external/opus/celt/pitch.c',
  '../../external/opus/celt/celt_lpc.c',
  '../../external/opus/celt/quant_bands.c',
  '../../external/opus/celt/rate.c',
  '../../external/opus/celt/vq.c',
  '../../external/opus/silk/CNG.c',
  '../../external/opus/silk/code_signs.c',
  '../../external/opus/silk/init_decoder.c',
  '../../external/opus/silk/decode_core.c',
  '../../external/opus/silk/decode_frame.c',
  '../../external/opus/silk/decode_parameters.c',
  '../../external/opus/silk/decode_indices.c',
  '../../external/opus/silk/decode_pulses.c',
  '../../external/opus/silk/decoder_set_fs.c',
  '../../external/opus/silk/dec_API.c',
  '../../external/opus/silk/enc_API.c',
  '../../external/opus/silk/encode_indices.c',
  '../../external/opus/silk/encode_pulses.c',
  '../../external/opus/silk/gain_quant.c',
  '../../external/opus/silk/interpolate.c',
  '../../external/opus/silk/LP_variable_cutoff.c',
  '../../external/opus/silk/NLSF_decode.c',
  '../../external/opus/silk/NSQ.c',
  '../../external/opus/silk/NSQ_del_dec.c',
  '../../external/opus/silk/PLC.c',
  '../../external/opus/silk/shell_coder.c',
  '../../external/opus/silk/tables_gain.c',
  '../../external/opus/silk/tables_LTP.c',
  '../../external/opus/silk/tables_NLSF_CB_NB_MB.c',
  '../../external/opus/silk/tables_NLSF_CB_WB.c',
  '../../external/opus/silk/tables_other.c',
  '../../external/opus/silk/tables_pitch_lag.c',
  '../../external/opus/silk/tables_pulses_per_block.c',
  '../../external/opus/silk/VAD.c',
  '../../external/opus/silk/control_audio_bandwidth.c',
  '../../external/opus/silk/quant_LTP_gains.c',
  '../../external/opus/silk/VQ_WMat_EC.c',
  '../../external/opus/silk/HP_variable_cutoff.c',
  '../../external/opus/silk/NLSF_encode.c',
  '../../external/opus/silk/NLSF_VQ.c',
  '../../external/opus/silk/NLSF_unpack.c',
  '../../external/opus/silk/NLSF_del_dec_quant.c',
  '../../external/opus/silk/process_NLSFs.c',
  '../../external/opus/silk/stereo_LR_to_MS.c',
  '../../external/opus/silk/stereo_MS_to_LR.c',
  '../../external/opus/silk/check_control_input.c',
  '../../external/opus/silk/control_SNR.c',
  '../../external/opus/silk/init_encoder.c',
  '../../external/opus/silk/control_codec.c',
  '../../external/opus/silk/A2NLSF.c',
  '../../external/opus/silk/ana_filt_bank_1.c',
  '../../external/opus/silk/biquad_alt.c',
  '../../external/opus/silk/bwexpander_32.c',
  '../../external/opus/silk/bwexpander.c',
  '../../external/opus/silk/debug.c',
  '../../external/opus/silk/decode_pitch.c',
  '../../external/opus/silk/inner_prod_aligned.c',
  '../../external/opus/silk/lin2log.c',
  '../../external/opus/silk/log2lin.c',
  '../../external/opus/silk/LPC_analysis_filter.c',
  '../../external/opus/silk/LPC_inv_pred_gain.c',
  '../../external/opus/silk/table_LSF_cos.c',
  '../../external/opus/silk/NLSF2A.c',
  '../../external/opus/silk/NLSF_stabilize.c',
  '../../external/opus/silk/NLSF_VQ_weights_laroia.c',
  '../../external/opus/silk/pitch_est_tables.c',
  '../../external/opus/silk/resampler.c',
  '../../external/opus/silk/resampler_down2_3.c',
  '../../external/opus/silk/resampler_down2.c',
  '../../external/opus/silk/resampler_private_AR2.c',
  '../../external/opus/silk/resampler_private_down_FIR.c',
  '../../external/opus/silk/resampler_private_IIR_FIR.c',
  '../../external/opus/silk/resampler_private_up2_HQ.c',
  '../../external/opus/silk/resampler_rom.c',
  '../../external/opus/silk/sigm_Q15.c',
  '../../external/opus/silk/sort.c',
  '../../external/opus/silk/sum_sqr_shift.c',
  '../../external/opus/silk/stereo_decode_pred.c',
  '../../external/opus/silk/stereo_encode_pred.c',
  '../../external/opus/silk/stereo_find_predictor.c',
  '../../external/opus/silk/stereo_quant_pred.c',
  '../../external/opus/silk/LPC_fit.c',
  '../../external/opus/silk/float/apply_sine_window_FLP.c',
  '../../external/opus/silk/float/corrMatrix_FLP.c',
  '../../external/opus/silk/float/encode_frame_FLP.c',
  '../../external/opus/silk/float/find_LPC_FLP.c',
  '../../external/opus/silk/float/find_LTP_FLP.c',
  '../../external/opus/silk/float/find_pitch_lags_FLP.c',
  '../../external/opus/silk/float/find_pred_coefs_FLP.c',
  '../../external/opus/silk/float/LPC_analysis_filter_FLP.c',
  '../../external/opus/silk/float/LTP_analysis_filter_FLP.c',
  '../../external/opus/silk/float/LTP_scale_ctrl_FLP.c',
  '../../external/opus/silk/float/noise_shape_analysis_FLP.c',
  '../../external/opus/silk/float/process_gains_FLP.c',
  '../../external/opus/silk/float/regularize_correlations_FLP.c',
  '../../external/opus/silk/float/residual_energy_FLP.c',
  '../../external/opus/silk/float/warped_autocorrelation_FLP.c',
  '../../external/opus/silk/float/wrappers_FLP.c',
  '../../external/opus/silk/float/autocorrelation_FLP.c',
  '../../external/opus/silk/float/burg_modified_FLP.c',
  '../../external/opus/silk/float/bwexpander_FLP.c',
  '../../external/opus/silk/float/energy_FLP.c',
  '../../external/opus/silk/float/inner_product_FLP.c',
  '../../external/opus/silk/float/k2a_FLP.c',
  '../../external/opus/silk/float/LPC_inv_pred_gain_FLP.c',
  '../../external/opus/silk/float/pitch_analysis_core_FLP.c',
  '../../external/opus/silk/float/scale_copy_vector_FLP.c',
  '../../external/opus/silk/float/scale_vector_FLP.c',
  '../../external/opus/silk/float/schur_FLP.c',
  '../../external/opus/silk/float/sort_FLP.c',
  '../../external/opus/src/opus.c',
  '../../external/opus/src/opus_decoder.c',
  '../../external/opus/src/opus_encoder.c',
  '../../external/opus/src/extensions.c',
  '../../external/opus/src/opus_multistream.c',
  '../../external/opus/src/opus_multistream_encoder.c',
  '../../external/opus/src/opus_multistream_decoder.c',
  '../../external/opus/src/repacketizer.c',
  '../../external/opus/src/opus_projection_encoder.c',
  '../../external/opus/src/opus_projection_decoder.c',
  '../../external/opus/src/mapping_matrix.c',
  '../../external/opus/src/analysis.c',
  '../../external/opus/src/mlp.c',
  '../../external/opus/src/mlp_data.c',
)
if arch == 'aarch64'
  opus_sources += files(
    '../../external/opus/celt/arm/celt_neon_intr.c',
    '../../external/opus/celt/arm/pitch_neon_intr.c',
    '../../external/opus/silk/arm/biquad_alt_neon_intr.c',
    '../../external/opus/silk/arm/LPC_inv_pred_gain_neon_intr.c',
    '../../external/opus/silk/arm/NSQ_del_dec_neon_intr.c',
    '../../external/opus/silk/arm/NSQ_neon.c',
  )
else
  opus_sources += files(
    '../../external/opus/celt/x86/pitch_sse.c',
    '../../external/opus/celt/x86/pitch_sse2.c',
    '../../external/opus/celt/x86/vq_sse2.c',
    '../../external/opus/celt/x86/celt_lpc_sse4_1.c',
    '../../external/opus/celt/x86/pitch_sse4_1.c',
    '../../external/opus/celt/x86/pitch_avx.c',
    '../../external/opus/silk/x86/NSQ_sse4_1.c',
    '../../external/opus/silk/x86/NSQ_del_dec_sse4_1.c',
    '../../external/opus/silk/x86/VAD_sse4_1.c',
    '../../external/opus/silk/x86/VQ_WMat_EC_sse4_1.c',
    '../../external/opus/silk/x86/NSQ_del_dec_avx2.c',
    '../../external/opus/silk/float/x86/inner_product_FLP_avx2.c',
  )
endif
# OPUS_BUILD gives the API, which upstream marks OPUS_EXPORT, default visibility; the rest is hidden.
opus_library = static_library(
  'opus',
  opus_sources,
  sources: opus_config,
  c_args: user_flags + user_include + opus_include + [
    '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
    '-I' + opus_root,
    '-I' + opus_root / 'celt',
    '-I' + opus_root / 'silk',
    '-I' + opus_root / 'silk' / 'float',
    '-I' + opus_root / 'silk' / 'fixed',
    '-I' + opus_root / 'dnn',
    '-DOPUS_BUILD',
    '-DHAVE_CONFIG_H',
    '-fvisibility=hidden',
  ],
  pic: true,
)
opus_sdk_headers = []
foreach header : ['opus.h', 'opus_defines.h', 'opus_multistream.h', 'opus_projection.h', 'opus_types.h']
  opus_sdk_headers += 'opus/' + header + '=' + opus_root / 'include' / header
endforeach
