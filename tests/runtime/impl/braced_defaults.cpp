//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <braced_defaults.hpp>

#include <numeric>

namespace einsums::fixture {

int braced(Options options) {
    return options.depth;
}

int typed(Options options) {
    return options.depth;
}

int by_ref(Settings const &settings) {
    return settings.level();
}

int with_args(Settings settings) {
    return settings.level();
}

std::size_t count(std::vector<std::size_t> const &shape) {
    return shape.size();
}

std::size_t total(std::vector<int> values) {
    return static_cast<std::size_t>(std::accumulate(values.begin(), values.end(), 0));
}

std::size_t length(std::string const &text) {
    return text.size();
}

int maybe(std::optional<int> value) {
    return value.value_or(-1);
}

int pointer(Options const *options) {
    return options != nullptr ? options->depth : -1;
}

double scalar(double x) {
    return x;
}

} // namespace einsums::fixture
