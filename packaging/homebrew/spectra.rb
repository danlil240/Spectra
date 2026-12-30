# Homebrew formula for Spectra
# GENERATED from packaging/homebrew/spectra.rb.in by tools/update_packaging.sh
# (version from version.txt, sha256 of the GitHub source tarball).  Edit the
# template, not this file.
#
# Install: brew install spectra (after tap setup)
# Or:      brew install --build-from-source spectra

class Spectra < Formula
  desc "GPU-accelerated scientific plotting library"
  homepage "https://github.com/danlil240/Spectra"
  url "https://github.com/danlil240/Spectra/archive/refs/tags/v0.10.0.tar.gz"
  sha256 "spectra_hash_pending"
  license "MIT"
  head "https://github.com/danlil240/Spectra.git", branch: "main"

  option "with-px4", "Install the PX4 add-on (spectra-px4): flight logs and live MAVLink"

  depends_on "cmake" => :build
  depends_on "glslang" => :build
  depends_on "vulkan-headers" => :build
  depends_on "glfw"
  depends_on "lz4"
  depends_on "molten-vk"
  depends_on "vulkan-loader"
  depends_on "zstd"

  def install
    args = %W[
      -DCMAKE_BUILD_TYPE=Release
      -DSPECTRA_USE_SYSTEM_GLFW=ON
      -DSPECTRA_USE_ROS2=OFF
      -DSPECTRA_BUILD_EXAMPLES=OFF
      -DSPECTRA_BUILD_TESTS=OFF
      -DSPECTRA_BUILD_GOLDEN_TESTS=OFF
    ]

    system "cmake", "-B", "build", *std_cmake_args, *args
    system "cmake", "--build", "build"
    system "cmake", "--install", "build", "--component", "Unspecified"
    system "cmake", "--install", "build", "--component", "dev"
    system "cmake", "--install", "build", "--component", "px4" if build.with? "px4"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/spectra-backend --version")
  end
end
