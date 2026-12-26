package io.github.make_the_snow_fall.snowvault.ui.theme

import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Shapes
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import android.os.Build
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.platform.LocalContext

private val DarkColorScheme = darkColorScheme(
    primary = Color(0xFF6EDAC7),
    onPrimary = Color(0xFF00382F),
    primaryContainer = Color(0xFF154A43),
    onPrimaryContainer = Color(0xFF98F3DF),
    background = Color(0xFF101719),
    surface = Color(0xFF101719),
    surfaceVariant = Color(0xFF1D292C),
    onBackground = Color(0xFFE7EFF1),
    onSurface = Color(0xFFE7EFF1),
    onSurfaceVariant = Color(0xFFB0C1C5),
    outline = Color(0xFF899EA2),
    outlineVariant = Color(0xFF304044),
    secondary = Color(0xFF6EDAC7),
    secondaryContainer = Color(0xFF164740),
    onSecondaryContainer = Color(0xFFAFF7E9)
)

private val LightColorScheme = lightColorScheme(
    primary = Color(0xFF006B60),
    onPrimary = Color.White,
    primaryContainer = Color(0xFFDCF5EF),
    onPrimaryContainer = Color(0xFF00594E),
    background = Color(0xFFFAFCFC),
    surface = Color(0xFFFAFCFC),
    surfaceVariant = Color(0xFFEDF3F4),
    onBackground = Color(0xFF16262D),
    onSurface = Color(0xFF16262D),
    onSurfaceVariant = Color(0xFF506368),
    outline = Color(0xFF788A8F),
    outlineVariant = Color(0xFFDBE5E6),
    secondary = Color(0xFF006B60),
    secondaryContainer = Color(0xFFDCF5EF),
    onSecondaryContainer = Color(0xFF00594E)
)

@Composable
fun VeraTheme(
    darkTheme: Boolean = isSystemInDarkTheme(),
    // Dynamic color is available on Android 12+
    dynamicColor: Boolean = false,
    content: @Composable () -> Unit
) {
    val colorScheme = when {
        dynamicColor && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S -> {
            val context = LocalContext.current
            if (darkTheme) dynamicDarkColorScheme(context) else dynamicLightColorScheme(context)
        }

        darkTheme -> DarkColorScheme
        else -> LightColorScheme
    }

    MaterialTheme(
        colorScheme = colorScheme,
        shapes = Shapes(
            small = RoundedCornerShape(8.dp),
            medium = RoundedCornerShape(12.dp),
            large = RoundedCornerShape(16.dp)
        ),
        typography = Typography,
        content = content
    )
}