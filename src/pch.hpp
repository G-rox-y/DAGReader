#pragma once

#include <spdlog/spdlog.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <inipp/inipp.h>

#ifdef HAS_OPENMP
#include <omp.h>
#endif

#include <mutex>
#include <thread>
#include <atomic>
#include <condition_variable>

#include <chrono>
#include <memory>
#include <fstream>
#include <filesystem>

#include <exception>

#include <map>
#include <set>
#include <list>
#include <array>
#include <queue>
#include <tuple>
#include <vector>
#include <string>
#include <sstream>
#include <variant>
#include <utility>
#include <optional>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <initializer_list>

#include <cctype>
#include <limits>
#include <random>
#include <ranges>
#include <algorithm>


#ifdef _WIN32
#include <windows.h>
#endif

// this is a header for precompiling