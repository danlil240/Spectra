// Part of every macOS program that loads native plugins: it says that the
// program holds all of Spectra (program_hosts_native_plugins()).
extern "C" __attribute__((visibility("default"), used)) const int spectra_native_plugin_host = 1;
