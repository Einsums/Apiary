//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <inheritance.hpp>

namespace einsums::fixture {

DenseTensor::DenseTensor() = default;

double DenseTensor::norm() const {
    return 1.0;
}

int DenseTensor::size() const {
    return 4;
}

BlockTensor::BlockTensor() = default;

double BlockTensor::norm() const {
    return 2.0;
}

} // namespace einsums::fixture
