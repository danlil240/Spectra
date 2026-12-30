# Spectra APT Repository

Add this repository to install and auto-upgrade Spectra via `apt`:

```bash
curl -fsSL https://danlil240.github.io/Spectra/apt/spectra-archive-keyring.asc \
  | sudo gpg --dearmor -o /etc/apt/keyrings/spectra.gpg

# Use your Ubuntu codename: jammy (22.04), noble (24.04) or resolute (26.04)
echo "deb [signed-by=/etc/apt/keyrings/spectra.gpg] https://danlil240.github.io/Spectra/apt $(lsb_release -cs) main" \
  | sudo tee /etc/apt/sources.list.d/spectra.list

sudo apt update
sudo apt install spectra
```

`spectra` holds the programs. To compile C++ programs that use Spectra, also install `spectra-dev`: the
static libraries, the headers and the CMake package. Up to 0.9.2 they were part of `spectra`.

The add-ons are in the same repository: `spectra-px4` for all three Ubuntu versions, and `spectra-ros` for
Ubuntu 24.04 (noble) with ROS 2 Jazzy and Ubuntu 26.04 (resolute) with ROS 2 Lyrical. `spectra-ros` also
needs the ROS 2 package source, see
[Install spectra-ros](https://danlil240.github.io/Spectra/ros2-adapter.html#install).
