/// @file    ObservationPolicy.cs
/// @brief   観測 snapshot の保持数・容量・寿命の方針を表す値。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Buffers;
using System.Text;
using System.Text.Json;
using Fbzz;
using System.Collections;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;
namespace Fbzz.ManagedHost;

public sealed record ObservationPolicy(int HandleCapacity = 32, long ResidentBytes = 1048576,
    long? SpoolBytes = null, long? TotalStorageBytes = null, long LifetimeMilliseconds = 60000);
