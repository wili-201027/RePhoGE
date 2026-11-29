#include "TFFSELShaders.h"

IMPLEMENT_GLOBAL_SHADER(
    FTFFTransportCS,
    "/Plugin/TFFSEL/Private/TFFTransport.usf",
    "TFFTransportCS",
    SF_Compute);

IMPLEMENT_GLOBAL_SHADER(
    FTFFAnchorTransportCS,
    "/Plugin/TFFSEL/Private/TFFAnchorTransport.usf",
    "TFFAnchorTransportCS",
    SF_Compute);

IMPLEMENT_GLOBAL_SHADER(
    FTFFAnchorDebugViewCS,
    "/Plugin/TFFSEL/Private/TFFAnchorDebugView.usf",
    "TFFAnchorDebugViewCS",
    SF_Compute);

IMPLEMENT_GLOBAL_SHADER(
    FTFFOracleCS,
    "/Plugin/TFFSEL/Private/TFFOracle.usf",
    "TFFOracleCS",
    SF_Compute);

IMPLEMENT_GLOBAL_SHADER(
    FSELShadowCorrectionCS,
    "/Plugin/TFFSEL/Private/SELShadow.usf",
    "SELShadowCorrectionCS",
    SF_Compute);

IMPLEMENT_GLOBAL_SHADER(
    FTFFSELCompositionCS,
    "/Plugin/TFFSEL/Private/TFFComposition.usf",
    "TFFSELCompositionCS",
    SF_Compute);

IMPLEMENT_GLOBAL_SHADER(
    FSELSpecularResolveCS,
    "/Plugin/TFFSEL/Private/SELSpecular.usf",
    "SELSpecularResolveCS",
    SF_Compute);

IMPLEMENT_GLOBAL_SHADER(
    FSELCausticResolveCS,
    "/Plugin/TFFSEL/Private/SELCaustic.usf",
    "SELCausticResolveCS",
    SF_Compute);

IMPLEMENT_GLOBAL_SHADER(
    FTFFSELDebugViewCS,
    "/Plugin/TFFSEL/Private/TFFDebugView.usf",
    "TFFDebugViewCS",
    SF_Compute);
