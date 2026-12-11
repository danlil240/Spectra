// Builds only if spectra::spectra carries everything a consumer needs: the
// include directories, C++20 and the link dependencies.
#include <spectra/easy.hpp>

#include <vector>

// The installed package does not pass Spectra's internal build definitions on
// (the build-tree package, which shares its targets with this project, does).
#if defined(SPECTRA_CONSUMER_INSTALLED_PACKAGE) \
    && (defined(SPECTRA_USE_IMGUI) || defined(IMGUI_USE_WCHAR32) || defined(SPECTRA_USE_EIGEN))
    #error "internal Spectra build definitions leaked to the consumer"
#endif

int main(int argc, char**)
{
    // Not run by the test: the program only has to compile and link.
    if (argc > 1000)
    {
        std::vector<float> x = {0.0f, 1.0f, 2.0f};
        std::vector<float> y = {0.0f, 1.0f, 4.0f};
        spectra::plot(x, y, "r--o").label("y = x^2");
        spectra::show();
    }
    return 0;
}
