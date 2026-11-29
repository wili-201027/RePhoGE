#if WITH_DEV_AUTOMATION_TESTS

#include "TFFSELRender.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FTFFSELAnchorNeighborGraphTest,
    "TFFSEL.Transport.AnchorNeighborGraph",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTFFSELAnchorNeighborGraphTest::RunTest(const FString& Parameters)
{
    TArray<FTFFAnchorGPU> Anchors;
    Anchors.SetNum(4);

    Anchors[0].PositionRadius = FVector4f(10.0f, 0.0f, 0.0f, 10.0f);
    Anchors[0].SurfaceGroup = 1;
    Anchors[1].PositionRadius = FVector4f(60.0f, 0.0f, 0.0f, 10.0f);
    Anchors[1].SurfaceGroup = 1;
    Anchors[2].PositionRadius = FVector4f(-20.0f, 0.0f, 0.0f, 10.0f);
    Anchors[2].SurfaceGroup = 1;
    Anchors[3].PositionRadius = FVector4f(40.0f, 0.0f, 0.0f, 10.0f);
    Anchors[3].SurfaceGroup = 2;

    BuildTFFAnchorNeighborGraph(Anchors, 25.0f, 80.0f);

    TestEqual(TEXT("anchor zero has two same-group neighbors"), Anchors[0].NeighborCount, 2u);
    TestEqual(TEXT("nearest neighbor is sorted first"), Anchors[0].Neighbors[0], 2u);
    TestEqual(TEXT("second neighbor is sorted by distance"), Anchors[0].Neighbors[1], 1u);
    TestEqual(TEXT("different surface group is excluded"), Anchors[3].NeighborCount, 0u);
    TestEqual(TEXT("unassigned neighbor slots remain invalid"),
        Anchors[0].Neighbors[2], 0xFFFFFFFFu);

    return true;
}

#endif
