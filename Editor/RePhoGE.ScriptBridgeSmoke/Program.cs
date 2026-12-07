using RePhoGE.Editor.Services;

if (args.Length != 1)
{
    Console.Error.WriteLine("Usage: RePhoGE.ScriptBridgeSmoke <path-to-native-scripting-library>");
    return 2;
}

try
{
    using var runtime = new ScriptingRuntime(args[0]);
    runtime.LoadText("""
        var counter 0
        node 1 Event OnStart
        node 2 GetVar counter
        node 3 Const 1
        node 4 Add
        node 5 SetVar counter
        exec 1 0 5
        data 2 4 0
        data 3 4 1
        data 4 5 0
        var root 0
        node 6 Event OnMath
        node 7 Const 16
        node 8 CallHost sqrt
        node 9 SetVar root
        exec 6 0 9
        data 7 8 0
        data 8 9 0
        """);
    runtime.FireEvent("OnStart");
    runtime.Update(0.5);
    if (runtime.GetVariable("counter") != 1.0)
    {
        throw new InvalidOperationException("The C#-to-native script call returned an unexpected value.");
    }

    runtime.FireEvent("OnMath");
    if (runtime.GetVariable("root") != 4.0)
    {
        throw new InvalidOperationException("The native built-in host function did not execute.");
    }

    runtime.SetVariable("counter", 7.0);
    if (runtime.GetVariable("counter") != 7.0)
    {
        throw new InvalidOperationException("The C# variable write did not reach the native runtime.");
    }

    runtime.LoadText("""
        node 1 Event OnStart
        node 2 Const 1
        node 3 Const 0
        node 4 Div
        node 5 Print
        exec 1 0 5
        data 2 4 0
        data 3 4 1
        data 4 5 0
        """);
    try
    {
        runtime.FireEvent("OnStart");
        throw new InvalidOperationException("The native script error did not cross the C ABI.");
    }
    catch (InvalidOperationException exception) when (
        exception.Message.Contains("division by zero", StringComparison.Ordinal))
    {
    }

    Console.WriteLine("C# scripting bridge smoke test passed.");
    return 0;
}
catch (Exception exception)
{
    Console.Error.WriteLine(exception);
    return 1;
}
