#pragma once

/// @todo Drop this piece of shit after creating module system.
namespace utils
{
/// @brief Basic class for singleton pattern designed classes.
/// @note  Not copyable, not movable.
template <typename T> //
class singleton
{
protected:
  /// @brief Default ctor to avoid compilation errors.
  inline singleton() noexcept = default;

public:
  /// @brief Returns instance of singleton class.
  static T &get_instance()
  {
    static T instance;
    return instance;
  }

  singleton(const singleton &) = delete;
  singleton &operator=(const singleton &) = delete;
  singleton(singleton &&) = delete;
  singleton &operator=(singleton &&) = delete;
};

} // namespace utils
