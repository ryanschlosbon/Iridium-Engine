# iridium_color: scene-linear color spaces and the output transform.
add_library(iridium_color STATIC
        SceneColor.cpp
        OutputTransformConfig.cpp
        AcesOutputLut.cpp
        Aces2.cpp
        OutputOperator.cpp
        IridiumNeutral.cpp
        CompatibilityOperators.cpp
        ColorGrade.cpp
        ColorLooks.cpp
        ColorLut.cpp
        ColorScience.cpp
        DisplayAdaptation.cpp
        Spectral.cpp
        cie/CieXyz1931TwoDegree.cpp
        cie/CieCfb2015TwoDegree.cpp
        cie/CieStandardIlluminantD65.cpp
)
target_link_libraries(iridium_color PUBLIC iridium_core)
iridium_target_pch(iridium_color ENGINE)
