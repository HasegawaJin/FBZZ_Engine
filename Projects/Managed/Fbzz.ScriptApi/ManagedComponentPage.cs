/// @file    ManagedComponentPage.cs
/// @brief   Component 列挙の 1 ページ分の結果を表す内部値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

internal readonly record struct ManagedComponentPage(int Written, uint NextOffset, bool Complete);
