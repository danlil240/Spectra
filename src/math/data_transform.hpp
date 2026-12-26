#pragma once

#include <atomic>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace spectra
{

// ─── Transform types ────────────────────────────────────────────────────────

enum class TransformType
{
    Identity,        // No-op passthrough
    Log10,           // log10(x), skips non-positive values
    Ln,              // ln(x), skips non-positive values
    Abs,             // |x|
    Negate,          // -x
    Normalize,       // Scale to [0, 1] range
    Standardize,     // (x - mean) / stddev (z-score)
    Derivative,      // dy/dx (finite differences)
    CumulativeSum,   // Running sum
    Diff,            // First difference: y[i] - y[i-1]
    Scale,           // Multiply by a constant
    Offset,          // Add a constant
    Clamp,           // Clamp to [min, max]
    FFT,             // Left-sided FFT magnitude spectrum (frequency domain)
    Custom,          // User-provided function
};

// ─── Transform parameters ───────────────────────────────────────────────────

struct TransformParams
{
    double scale_factor    = 1.0;     // For Scale transform
    double offset_value    = 0.0;     // For Offset transform
    double clamp_min       = 0.0;     // For Clamp transform
    double clamp_max       = 1.0;     // For Clamp transform
    float  log_base        = 10.0f;   // For custom log base (unused by Log10/Ln)
    bool   fft_db          = false;   // For FFT: output in dB (20*log10(mag))
    double fft_sample_rate = 0.0;     // For FFT: sample rate for frequency axis
    bool   fft_hann_window = false;   // For FFT: apply Hann window (coherent-gain compensated)
    bool   fft_remove_dc   = false;   // For FFT: subtract finite mean before FFT
};

// ─── Single transform step ──────────────────────────────────────────────────

// A single transform operation that can be applied to a data vector.
class DataTransform
{
   public:
    using CustomFunc   = std::function<float(float)>;
    using CustomXYFunc = std::function<void(std::span<const float> x_in,
                                            std::span<const float> y_in,
                                            std::vector<float>&    x_out,
                                            std::vector<float>&    y_out)>;

    // Construct a built-in transform
    explicit DataTransform(TransformType          type   = TransformType::Identity,
                           const TransformParams& params = {});

    // Construct a custom per-element transform
    DataTransform(const std::string& name, CustomFunc func);

    // Construct a custom X-Y transform (can change both x and y, and length)
    DataTransform(const std::string& name, CustomXYFunc func);

    // Apply this transform to Y data only (X passes through unchanged).
    // Returns transformed Y values. Output may be shorter than input
    // for transforms like Derivative or Diff.
    void apply_y(std::span<const float> x_in,
                 std::span<const float> y_in,
                 std::vector<float>&    x_out,
                 std::vector<float>&    y_out) const;

    // The same on exact values.  A transform registered by a plugin still gets
    // floats, which is what its callback takes.
    void apply_y(std::span<const double> x_in,
                 std::span<const double> y_in,
                 std::vector<double>&    x_out,
                 std::vector<double>&    y_out) const;

    // Apply to a single value (for per-element transforms only).
    // Returns NaN for transforms that require the full array.
    float apply_scalar(float value) const;

    // Metadata
    TransformType          type() const { return type_; }
    const std::string&     name() const { return name_; }
    const TransformParams& params() const { return params_; }
    TransformParams&       params_mut() { return params_; }

    // Whether this transform can be applied per-element (vs needing full array)
    bool is_elementwise() const;

    // Whether this transform changes the length of the data
    bool changes_length() const;

    // Human-readable description
    std::string description() const;

    // Whether this transform can run.  Built-in and host transforms always can.
    // A custom transform registered by a plugin shares one state with every copy
    // of it (registry entry, get_transform() results, pipeline steps, saved
    // pipelines): it is unavailable while its plugin is disabled, and for good
    // once the plugin unloads or the registration is removed or replaced.  An
    // unavailable transform never calls its callback: apply_y() passes the data
    // through unchanged (identity) and apply_scalar() returns the input.  A
    // callback that throws or crashes gives the same result and makes the
    // transform unavailable until its plugin is enabled again.
    bool is_available() const;

   private:
    friend class TransformRegistry;

    // Callbacks of a custom transform, shared by all copies so that disabling
    // or unloading the owner reaches every retained copy.
    struct CustomState
    {
        CustomFunc   func;
        CustomXYFunc xy_func;
        double (*exact)(double) = nullptr;   // func in double, for sin, exp, ...
        std::atomic<bool>         enabled{true};
        std::atomic<bool>         alive{true};
        mutable std::shared_mutex mutex;   // shared: apply; unique: revoke
    };

    enum class CustomKind : std::uint8_t
    {
        None,
        Scalar,
        XY,
    };

    TransformType                type_;
    std::string                  name_;
    TransformParams              params_;
    CustomKind                   custom_kind_ = CustomKind::None;
    std::shared_ptr<CustomState> custom_;

    // Wraps a state already holding its callback (see TransformRegistry).
    DataTransform(const std::string& name, std::shared_ptr<CustomState> state, CustomKind kind);

    // Runs a callback of custom_.  False when it failed: it is switched off then.
    template <typename Fn>
    bool run_custom(Fn&& fn) const;

    // Registry-side controls of the shared custom state (no-ops otherwise).
    void set_custom_enabled(bool enabled) const;
    // Drops the callbacks for good, waiting for in-flight calls to finish.
    void revoke_custom() const;
    // Whether both transforms are copies of the same custom registration.
    bool same_custom(const DataTransform& other) const
    {
        return custom_ != nullptr && custom_ == other.custom_;
    }

    // Built-in transform implementations
    void apply_identity(std::span<const double> x_in,
                        std::span<const double> y_in,
                        std::vector<double>&    x_out,
                        std::vector<double>&    y_out) const;
    void apply_log10(std::span<const double> x_in,
                     std::span<const double> y_in,
                     std::vector<double>&    x_out,
                     std::vector<double>&    y_out) const;
    void apply_ln(std::span<const double> x_in,
                  std::span<const double> y_in,
                  std::vector<double>&    x_out,
                  std::vector<double>&    y_out) const;
    void apply_abs(std::span<const double> x_in,
                   std::span<const double> y_in,
                   std::vector<double>&    x_out,
                   std::vector<double>&    y_out) const;
    void apply_negate(std::span<const double> x_in,
                      std::span<const double> y_in,
                      std::vector<double>&    x_out,
                      std::vector<double>&    y_out) const;
    void apply_normalize(std::span<const double> x_in,
                         std::span<const double> y_in,
                         std::vector<double>&    x_out,
                         std::vector<double>&    y_out) const;
    void apply_standardize(std::span<const double> x_in,
                           std::span<const double> y_in,
                           std::vector<double>&    x_out,
                           std::vector<double>&    y_out) const;
    void apply_derivative(std::span<const double> x_in,
                          std::span<const double> y_in,
                          std::vector<double>&    x_out,
                          std::vector<double>&    y_out) const;
    void apply_cumulative_sum(std::span<const double> x_in,
                              std::span<const double> y_in,
                              std::vector<double>&    x_out,
                              std::vector<double>&    y_out) const;
    void apply_diff(std::span<const double> x_in,
                    std::span<const double> y_in,
                    std::vector<double>&    x_out,
                    std::vector<double>&    y_out) const;
    void apply_scale(std::span<const double> x_in,
                     std::span<const double> y_in,
                     std::vector<double>&    x_out,
                     std::vector<double>&    y_out) const;
    void apply_offset(std::span<const double> x_in,
                      std::span<const double> y_in,
                      std::vector<double>&    x_out,
                      std::vector<double>&    y_out) const;
    void apply_clamp(std::span<const double> x_in,
                     std::span<const double> y_in,
                     std::vector<double>&    x_out,
                     std::vector<double>&    y_out) const;
    void apply_fft(std::span<const double> x_in,
                   std::span<const double> y_in,
                   std::vector<double>&    x_out,
                   std::vector<double>&    y_out) const;
};

// ─── Transform pipeline ─────────────────────────────────────────────────────

// A chain of transforms applied in sequence.
// Each step's output becomes the next step's input.
class TransformPipeline
{
   public:
    TransformPipeline() = default;
    explicit TransformPipeline(const std::string& name) : name_(name) {}

    // Add a transform step to the end of the pipeline
    void push_back(const DataTransform& transform);
    void push_back(DataTransform&& transform);

    // Insert a transform at a specific position
    void insert(size_t index, const DataTransform& transform);

    // Remove a transform step by index
    void remove(size_t index);

    // Clear all steps
    void clear();

    // Move a step from one position to another
    void move_step(size_t from, size_t to);

    // Enable/disable a step (disabled steps are skipped)
    void set_enabled(size_t index, bool enabled);
    bool is_enabled(size_t index) const;

    // Apply the full pipeline to input data
    void apply(std::span<const float> x_in,
               std::span<const float> y_in,
               std::vector<float>&    x_out,
               std::vector<float>&    y_out) const;

    // Access steps
    size_t               step_count() const { return steps_.size(); }
    const DataTransform& step(size_t index) const { return steps_[index].transform; }
    DataTransform&       step_mut(size_t index) { return steps_[index].transform; }

    // Pipeline metadata
    const std::string& name() const { return name_; }
    void               set_name(const std::string& n) { name_ = n; }

    // Human-readable description of the full pipeline
    std::string description() const;

    // Check if pipeline is empty or all steps disabled (or unavailable)
    bool is_identity() const;

    // Whether every enabled step is available (see DataTransform::is_available).
    // Unavailable steps apply as identity.
    bool is_available() const;

   private:
    struct Step
    {
        DataTransform transform;
        bool          enabled = true;
    };

    std::string       name_;
    std::vector<Step> steps_;
};

// ─── Transform registry ─────────────────────────────────────────────────────

// Registry of available transforms and saved pipelines.
// Thread-safe via internal mutex.
class TransformRegistry
{
   public:
    TransformRegistry();

    // Get the singleton instance
    static TransformRegistry& instance();

    // Register a named custom transform.  `owner` is an opaque token (the
    // plugin module that registered it, nullptr for the host) used by
    // unregister_owner() / set_owner_enabled().
    void register_transform(const std::string&        name,
                            DataTransform::CustomFunc func,
                            const std::string&        description = "",
                            const void*               owner       = nullptr);

    // Register a named custom XY transform
    void register_xy_transform(const std::string&          name,
                               DataTransform::CustomXYFunc func,
                               const std::string&          description = "",
                               const void*                 owner       = nullptr);

    // Remove a custom transform by name.  A plugin-owned transform (non-null
    // owner) is also revoked in every retained copy (see
    // DataTransform::is_available); host transforms keep working in copies.
    // Registering a new transform under the name of a plugin-owned one revokes
    // the old one the same way.
    bool unregister_transform(const std::string& name);

    // Remove every custom transform registered with `owner` (nullptr: none) and
    // revoke it in every retained copy, including steps of saved pipelines, so
    // no callback into the owner stays reachable.  Returns the number removed.
    size_t unregister_owner(const void* owner);

    // Enable/disable every custom transform registered with `owner`.  Disabled
    // transforms stay registered but are not listed by available_transforms()
    // and get_transform() does not return them; retained copies (pipelines,
    // saved pipelines) apply them as identity until re-enabled.
    void set_owner_enabled(const void* owner, bool enabled);

    // Number of custom transforms (enabled or not) registered with `owner`.
    size_t count_owned(const void* owner) const;

    // Get a registered (enabled) custom or built-in transform by name
    bool get_transform(const std::string& name, DataTransform& out) const;

    // Get all available transform names (built-in + enabled custom)
    std::vector<std::string> available_transforms() const;

    // The description a custom transform was registered with ("" for a
    // built-in type or an unknown name).
    std::string custom_description(const std::string& name) const;

    // Save a pipeline preset
    void save_pipeline(const std::string& name, const TransformPipeline& pipeline);

    // Load a pipeline preset.  Like get_transform(), this fails (and leaves
    // `out` untouched) while an enabled step is unavailable because its plugin
    // is disabled or unloaded.  A step whose plugin was unloaded is rebound by
    // name to a transform registered again since (e.g. the plugin reloaded).
    bool load_pipeline(const std::string& name, TransformPipeline& out) const;

    // Get all saved pipeline names
    std::vector<std::string> saved_pipelines() const;

    // Remove a saved pipeline
    bool remove_pipeline(const std::string& name);

    // Create a DataTransform from a TransformType (factory)
    static DataTransform create(TransformType type, const TransformParams& params = {});

   private:
    struct CustomEntry
    {
        DataTransform transform;
        std::string   description;
        const void*   owner   = nullptr;
        bool          enabled = true;
    };

    // Creates the shared state of a registered transform.  Set by the
    // constructor, so it always points into the module that owns the registry
    // (the host): a plugin linking spectra statically (Windows) runs its own
    // copy of register_transform(), and a shared_ptr control block allocated
    // there would be released by retained copies after the plugin unloaded.
    // The callbacks themselves are dropped by unregister_owner() before unload.
    using StateFactory       = std::shared_ptr<DataTransform::CustomState> (*)();
    StateFactory make_state_ = nullptr;

    static std::shared_ptr<DataTransform::CustomState> make_custom_state();

    mutable std::mutex                                 mutex_;
    std::unordered_map<std::string, CustomEntry>       custom_transforms_;
    std::unordered_map<std::string, TransformPipeline> saved_pipelines_;

    void register_builtins();
};

// ─── Convenience free functions ─────────────────────────────────────────────

// Apply a single transform type to Y data
[[nodiscard]] std::vector<float> transform_y(std::span<const float> y,
                                             TransformType          type,
                                             const TransformParams& params = {});

// Apply a single transform to X-Y data
void transform_xy(std::span<const float> x_in,
                  std::span<const float> y_in,
                  std::vector<float>&    x_out,
                  std::vector<float>&    y_out,
                  TransformType          type,
                  const TransformParams& params = {});

// Get the human-readable name for a transform type
const char* transform_type_name(TransformType type);

// ─── Spectral estimation (Welch PSD, spectrogram) ───────────────────────────

enum class SpectralWindow
{
    Hann,   // periodic Hann: 0.5 - 0.5 cos(2 pi i / L)
    Hamming,
    Rectangular,
};

// What is taken off every segment first.
enum class SpectralDetrend
{
    Mean,
    Linear,   // the best straight line
    None,
};

// The discrete Fourier transform of @p buf, whose length is a power of two, in its place.
void fft_radix2(std::vector<std::complex<double>>& buf);

// Welch power spectral density estimate.
//
// One-sided, in units^2/Hz.  Every segment has `detrend` removed, is multiplied
// by the window and scaled by 1 / (fs * sum(w^2)), so integrating the PSD over
// frequency gives the signal variance (Parseval).  Segments of `nperseg`
// samples overlap by `overlap` (a fraction, clamped to [0, 0.95]).  Each
// segment is zero padded up to the next power of two (`nfft`) for the FFT; the
// window and its power stay `nperseg` long, so padding only interpolates the
// spectrum and does not change the integrated power.  Frequency resolution
// (bin spacing) is sample_rate_hz / nfft.
//
// The timestamps `t` (seconds) decide where a sample is, not its number:
//   - Evenly spaced samples have the rate of the best straight line through the
//     times, so times rounded to milliseconds do not change it.
//   - Uneven samples, or an even rate with some missing, are put on an even
//     grid at the usual rate, with values in between read off the line that
//     joins the samples.
//   - A segment reaches over a hole (a pause in the times, or samples without a
//     value) of up to a quarter of its length, filled in the same way, when at
//     least half of the segment is measured; power is per measured sample.
//     After a longer hole the segments start anew.
// `may_shorten` allows shorter segments, down to 16 samples, when the pauses
// leave no room for `nperseg` in three quarters of the samples.
struct SpectralSampling
{
    double rate_hz{0.0};
    bool   uneven{false};   // more than 1 % of the steps are 20 % off the usual one
    size_t pauses{0};       // holes of more than 5 steps
    double used_s{0.0};     // the time the segments cover, ...
    double total_s{0.0};    // ... of the time from the first sample to the last
};

struct PsdResult
{
    std::vector<double> frequency_hz;   // nfft / 2 + 1 bins, DC to Nyquist
    std::vector<double> psd;            // units^2/Hz, same length
    double              sample_rate_hz{0.0};
    size_t              nperseg{0};    // window length used
    size_t              nfft{0};       // FFT length (next power of two >= nperseg)
    size_t              segments{0};   // segments averaged
    // Equivalent noise bandwidth of the window: a sine of amplitude A has its
    // peak at A^2 / (2 * enbw_hz) (A^2 / enbw_hz at 0 Hz and Nyquist).
    double           enbw_hz{0.0};
    SpectralSampling sampling;
    std::string      error;   // empty on success

    bool ok() const noexcept { return error.empty() && !psd.empty(); }
};

// Smallest accepted `nperseg`.
inline constexpr size_t kMinSpectralSegment = 8;

[[nodiscard]] PsdResult welch_psd(std::span<const double> t,
                                  std::span<const float>  y,
                                  size_t                  nperseg,
                                  double                  overlap     = 0.5,
                                  SpectralWindow          window      = SpectralWindow::Hann,
                                  bool                    may_shorten = false,
                                  SpectralDetrend         detrend     = SpectralDetrend::Mean);

// Short-time PSD in dB (10 log10(PSD), floored at -300 dB) laid out for
// Axes::imshow(db, cols, rows): row-major, `cols` = time_s.size() segments,
// `rows` = frequency_hz.size() bins.  Row 0 is the HIGHEST frequency (imshow
// draws row 0 at the top, so frequency grows upward); frequency_hz is listed
// in the same row order, so frequency_hz[r] belongs to row r.  time_s holds the
// segment centres in the timebase of `t`.  Scaling and sampling-rate rules are
// those of welch_psd(); each segment is one periodogram (no averaging).
struct SpectrogramResult
{
    std::vector<double> time_s;         // segment centres, ascending
    std::vector<double> frequency_hz;   // per row, descending (row 0 = Nyquist)
    std::vector<float>  db;             // row-major rows x cols
    size_t              cols{0};
    size_t              rows{0};
    double              sample_rate_hz{0.0};
    size_t              nperseg{0};
    size_t              nfft{0};
    SpectralSampling    sampling;
    std::string         error;

    bool ok() const noexcept { return error.empty() && !db.empty(); }
};

[[nodiscard]] SpectrogramResult spectrogram(std::span<const double> t,
                                            std::span<const float>  y,
                                            size_t                  nperseg,
                                            double                  overlap = 0.5,
                                            SpectralWindow          window  = SpectralWindow::Hann,
                                            bool                    may_shorten = false,
                                            SpectralDetrend detrend = SpectralDetrend::Mean);

}   // namespace spectra
