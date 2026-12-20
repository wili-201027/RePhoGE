using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace RePhoGE.Editor.Services;

public sealed class ScriptingRuntime : IDisposable
{
    private const uint AbiVersion = 1;
    private const uint LoadLibrarySearchDllLoadDir = 0x00000100;
    private const uint LoadLibrarySearchDefaultDirs = 0x00001000;
    private IntPtr _library;
    private IntPtr _runtime;

    private readonly DestroyDelegate _destroy;
    private readonly LoadFileDelegate _loadFile;
    private readonly LoadTextDelegate _loadText;
    private readonly FireEventDelegate _fireEvent;
    private readonly UpdateDelegate _update;
    private readonly GetVariableDelegate _getVariable;
    private readonly SetVariableDelegate _setVariable;
    private readonly LastErrorDelegate _lastError;

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate uint AbiVersionDelegate();

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate IntPtr CreateDelegate();

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void DestroyDelegate(IntPtr runtime);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int LoadFileDelegate(
        IntPtr runtime,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int LoadTextDelegate(
        IntPtr runtime,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string text);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int FireEventDelegate(
        IntPtr runtime,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string name);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int UpdateDelegate(IntPtr runtime, double deltaTime);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int GetVariableDelegate(
        IntPtr runtime,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string name,
        out double value);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int SetVariableDelegate(
        IntPtr runtime,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string name,
        double value);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate UIntPtr LastErrorDelegate(
        IntPtr runtime,
        [Out] byte[]? buffer,
        UIntPtr capacity);

    [DllImport("kernel32.dll", EntryPoint = "LoadLibraryExW", CharSet = CharSet.Unicode,
        ExactSpelling = true, SetLastError = true)]
    private static extern IntPtr LoadLibraryEx(
        string fileName, IntPtr file, uint flags);

    public ScriptingRuntime(string nativeLibraryPath)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(nativeLibraryPath);
        _library = LoadNativeLibrary(Path.GetFullPath(nativeLibraryPath));
        try
        {
            var getAbiVersion = Load<AbiVersionDelegate>("rpge_script_runtime_abi_version");
            if (getAbiVersion() != AbiVersion)
            {
                throw new InvalidOperationException(
                    $"Unsupported RePhoGE scripting ABI. Expected {AbiVersion}.");
            }

            var create = Load<CreateDelegate>("rpge_script_runtime_create");
            _destroy = Load<DestroyDelegate>("rpge_script_runtime_destroy");
            _loadFile = Load<LoadFileDelegate>("rpge_script_runtime_load_file");
            _loadText = Load<LoadTextDelegate>("rpge_script_runtime_load_text");
            _fireEvent = Load<FireEventDelegate>("rpge_script_runtime_fire_event");
            _update = Load<UpdateDelegate>("rpge_script_runtime_update");
            _getVariable = Load<GetVariableDelegate>("rpge_script_runtime_get_variable");
            _setVariable = Load<SetVariableDelegate>("rpge_script_runtime_set_variable");
            _lastError = Load<LastErrorDelegate>("rpge_script_runtime_last_error");
            _runtime = create();
            if (_runtime == IntPtr.Zero)
            {
                throw new InvalidOperationException("The native scripting runtime could not be created.");
            }
        }
        catch
        {
            NativeLibrary.Free(_library);
            _library = IntPtr.Zero;
            throw;
        }
    }

    public void LoadScript(string path)
    {
        EnsureOpen();
        Check(_loadFile(_runtime, Path.GetFullPath(path)), "load script");
    }

    public void LoadText(string text)
    {
        EnsureOpen();
        Check(_loadText(_runtime, text), "load script text");
    }

    public void FireEvent(string name)
    {
        EnsureOpen();
        Check(_fireEvent(_runtime, name), $"fire event '{name}'");
    }

    public void Update(double deltaTime)
    {
        EnsureOpen();
        Check(_update(_runtime, deltaTime), "update script");
    }

    public double GetVariable(string name)
    {
        EnsureOpen();
        Check(_getVariable(_runtime, name, out double value), $"read variable '{name}'");
        return value;
    }

    public void SetVariable(string name, double value)
    {
        EnsureOpen();
        Check(_setVariable(_runtime, name, value), $"set variable '{name}'");
    }

    public string LastError
    {
        get
        {
            EnsureOpen();
            var size = _lastError(_runtime, null, UIntPtr.Zero).ToUInt64();
            if (size == 0)
            {
                return string.Empty;
            }

            if (size >= int.MaxValue)
            {
                return "Native scripting error message is too large.";
            }

            var buffer = new byte[(int)size + 1];
            _lastError(_runtime, buffer, (UIntPtr)(uint)buffer.Length);
            return Encoding.UTF8.GetString(buffer, 0, (int)size);
        }
    }

    public void Dispose()
    {
        if (_runtime != IntPtr.Zero)
        {
            _destroy(_runtime);
            _runtime = IntPtr.Zero;
        }

        if (_library != IntPtr.Zero)
        {
            NativeLibrary.Free(_library);
            _library = IntPtr.Zero;
        }
    }

    private static IntPtr LoadNativeLibrary(string path)
    {
        if (!OperatingSystem.IsWindows())
        {
            return NativeLibrary.Load(path);
        }

        // Incluye el directorio del propio módulo para resolver libc++.dll y
        // otras dependencias del toolchain aunque no estén en el PATH del editor.
        var flags = LoadLibrarySearchDllLoadDir | LoadLibrarySearchDefaultDirs;
        var handle = LoadLibraryEx(path, IntPtr.Zero, flags);
        if (handle != IntPtr.Zero)
        {
            return handle;
        }

        var error = new Win32Exception(Marshal.GetLastWin32Error());
        throw new DllNotFoundException(
            $"Windows could not load RePhoGE scripting library '{path}': {error.Message} " +
            "Check that the DLL matches the editor architecture and that its C++ runtime " +
            "dependencies are present beside the module.",
            error);
    }

    private T Load<T>(string name) where T : Delegate =>
        Marshal.GetDelegateForFunctionPointer<T>(NativeLibrary.GetExport(_library, name));

    private void Check(int result, string operation)
    {
        EnsureOpen();
        if (result == 0)
        {
            var error = LastError;
            throw new InvalidOperationException(
                string.IsNullOrEmpty(error) ? $"Could not {operation}." : error);
        }
    }

    private void EnsureOpen()
    {
        ObjectDisposedException.ThrowIf(_runtime == IntPtr.Zero, this);
    }
}
