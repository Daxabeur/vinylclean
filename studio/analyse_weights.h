// VinylClean Studio — weights of the two linear models of analyse.cpp. Made by
// bench/advice/fit.py on 192 simulated records (free music + known defects); see
// bench/README.md. Original work.
#pragma once

namespace vcs { namespace anw {

constexpr int kIn = 46;                     // 2 × kSigns + 5 rates + the strength
constexpr double kLow = 2, kHigh = 10;       // damaged places per minute: risk called low below, high above
// Change of the cost from one strength to the next (audible defects left + places damaged, in
// units of 6 per minute + a tenth of the defects of the record).
constexpr float kStep[kIn + 1] = {
    -0.0216106f, -0.00242273f, 0.0516662f, -0.330069f, 0.f, 0.0513447f, -0.0314558f, 0.125799f, 1.68462f, -0.0385504f, -0.163073f, 2.61984f, 0.0733579f,
    7.25263f, -0.129162f, 0.0700231f, -2.88304f, -3.01497f, -0.111134f, 1.13664f, 0.0581734f, 0.061538f, -0.0468855f, 0.372207f, 0.f, -2.2225f,
    -0.111376f, -0.124157f, 2.40688f, -0.0256965f, 0.0782089f, 1.68391f, -0.00731442f, -14.3837f, -0.444929f, -0.135988f, 0.64973f, 0.312984f, -0.542127f,
    -2.4778f, -0.0472813f, -0.0192781f, 0.0281693f, 0.0639632f, 0.0417104f, 0.210235f, -0.189459f};
// log(1 + places damaged per minute).
constexpr float kHarm[kIn + 1] = {
    0.176927f, 0.0539134f, 0.141771f, -0.25821f, 0.f, 0.987115f, 0.0443467f, 0.290984f, 2.18056f, 0.0445727f, 0.323075f, 2.56712f, 0.122324f, 15.6982f,
    -0.066111f, 0.0293801f, -1.5536f, -0.607398f, 0.0983226f, 0.505019f, 0.134722f, -0.0147371f, -0.0260572f, 0.280709f, 0.f, -1.30813f, -0.0570775f,
    -0.0391636f, 2.01737f, -0.0150084f, 1.11721f, 1.1494f, -0.018481f, -12.47f, -0.2544f, -0.117906f, 0.734746f, 0.281179f, -0.0318092f, -1.00424f,
    -0.0348206f, -0.00434092f, 0.0696307f, 0.137894f, 0.171573f, 0.236187f, -0.693014f};
// Range of each input on those records: nothing is known outside it.
constexpr float kLeast[kIn] = {
    -3.18522f, -5.49972f, -3.70433f, -1.21754f, 0.f, -0.301854f, 0.f, 0.f, -0.521447f, -6.11148f, -0.427276f, 0.f, -2.58426f, 0.f, 0.f, 0.f, 0.f, 0.f,
    0.f, 0.f, -2.48375f, -3.51866f, -2.04735f, -0.700593f, 0.f, -0.273628f, 0.f, 0.f, -0.521447f, -4.12945f, -0.396052f, 0.f, -0.90414f, 0.f, 0.f, 0.f,
    0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
constexpr float kMost[kIn] = {
    0.f, 0.502851f, 3.19803f, 1.2982f, 0.f, 0.675254f, 5.4654f, 1.88087f, 0.54656f, 2.39112f, 0.450657f, 0.913996f, 5.68552f, 0.111537f, 0.929421f, 3.f,
    0.44f, 0.964535f, 0.928571f, 0.266667f, 0.f, 0.502851f, 3.19803f, 1.2982f, 0.f, 0.130618f, 5.19151f, 1.88087f, 0.414862f, 2.39112f, 0.277813f,
    0.882027f, 5.68552f, 0.0652744f, 0.929421f, 3.f, 0.416667f, 0.964535f, 0.928571f, 0.15625f, 9.27778f, 7.71468f, 7.70571f, 7.65492f, 8.12395f, 4.f};
// Average of each input on those records.
constexpr float kMean[kIn] = {
    -1.31242f, -2.21309f, -0.860605f, -0.380665f, 0.f, 0.00303273f, 2.68897f, 0.912342f, -0.0700731f, -1.9198f, 0.0837219f, 0.261424f, 0.384821f,
    0.0221441f, 0.70755f, 2.06683f, 0.0565501f, 0.0505081f, 0.343011f, 0.0138996f, -1.27227f, -1.02857f, 0.318925f, 0.17368f, 0.f, -0.00717043f, 2.25994f,
    1.1696f, -0.140653f, -0.793135f, 0.0157034f, 0.233357f, 1.44377f, 0.0163476f, 0.724381f, 1.82445f, 0.1277f, 0.232013f, 0.429951f, 0.0309715f,
    5.52389f, 4.86492f, 4.73533f, 4.34185f, 4.58336f, 2.f};

} } // namespace vcs::anw
