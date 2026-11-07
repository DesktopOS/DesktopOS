# <va/va_version.h>, which <va/va.h> includes from the va/ directory, so it is generated in one.
libva_version_configuration = configuration_data()
libva_version_configuration.set('VA_API_MAJOR_VERSION', libva_api_version[0])
libva_version_configuration.set('VA_API_MINOR_VERSION', libva_api_version[1])
libva_version_configuration.set('VA_API_MICRO_VERSION', libva_api_version[2])
libva_version_configuration.set('VA_API_VERSION', '.'.join(libva_api_version))
libva_version_header = configure_file(
  input: libva_root / 'va' / 'va_version.h.in',
  output: 'va_version.h',
  configuration: libva_version_configuration,
)
