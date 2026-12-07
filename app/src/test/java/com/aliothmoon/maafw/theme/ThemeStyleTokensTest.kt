package com.aliothmoon.maafw.theme

import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ThemeStyleTokensTest {

    @Test
    fun `all five flagship ThemeStyle entries exist with legacy names preserved`() {
        assertEquals(
            listOf(
                ThemeStyle.DEFAULT,
                ThemeStyle.SEMI_DESIGN,
                ThemeStyle.APPLE_HIG,
                ThemeStyle.MATERIAL_EXPRESSIVE,
                ThemeStyle.LINEAR_STUDIO,
            ),
            ThemeStyle.entries,
        )
        assertEquals("DEFAULT", ThemeStyle.DEFAULT.name)
        assertEquals("SEMI_DESIGN", ThemeStyle.SEMI_DESIGN.name)
    }

    @Test
    fun `colorSchemeOf yields distinct schemes and primaries for every preset across light dark and pure dark`() {
        fun signature(s: androidx.compose.material3.ColorScheme) = listOf(
            s.primary,
            s.primaryContainer,
            s.background,
            s.surface,
            s.surfaceContainer,
            s.outline,
        )
        val lightSchemes = ThemeStyle.entries.map { colorSchemeOf(it, dark = false) }
        val darkSchemes = ThemeStyle.entries.map { colorSchemeOf(it, dark = true) }
        val pureDarkSchemes = ThemeStyle.entries.map { colorSchemeOf(it, dark = true, pureBlack = true) }

        assertEquals(ThemeStyle.entries.size, lightSchemes.map(::signature).toSet().size)
        assertEquals(ThemeStyle.entries.size, darkSchemes.map(::signature).toSet().size)
        assertEquals(ThemeStyle.entries.size, pureDarkSchemes.map(::signature).toSet().size)
        assertEquals(ThemeStyle.entries.size, lightSchemes.map { it.primary }.toSet().size)
        assertEquals(ThemeStyle.entries.size, darkSchemes.map { it.primary }.toSet().size)
        assertEquals(ThemeStyle.entries.size, pureDarkSchemes.map { it.primary }.toSet().size)
    }

    @Test
    fun `toPureBlack keeps OLED separation and raised card containers distinct from pure black`() {
        ThemeStyle.entries.forEach { style ->
            val tokens = styleTokensOf(style)
            val normalDark = colorSchemeOf(style, dark = true, pureBlack = false)
            val pureDark = colorSchemeOf(style, dark = true, pureBlack = true)

            assertNotEquals("Normal dark background must differ from pure black for $style", Color.Black, normalDark.background)
            assertEquals(Color.Black, pureDark.background)
            assertEquals(Color.Black, pureDark.surface)
            assertTrue(pureDark.isPureBlackSurface())

            // Raised container tokens must never collapse into #000000
            assertNotEquals("surfaceContainer must stay raised for $style", Color.Black, pureDark.surfaceContainer)
            assertNotEquals("surfaceVariant must stay raised for $style", Color.Black, pureDark.surfaceVariant)
            assertNotEquals("surfaceContainerHigh must stay raised for $style", Color.Black, pureDark.surfaceContainerHigh)
            assertNotEquals("outline must stay legible for $style", Color.Black, pureDark.outline)

            // Every style retains visible card framing in PureDark; tonal-only cards also lift their container fill
            assertNotNull("Card border fallback required in PureDark for $style", cardBorderOf(pureDark, tokens))
            if (tokens.useTonalElevationOnly) {
                assertNotEquals(
                    "Tonal-only card fill must not melt into pure black for $style",
                    Color.Black,
                    cardContainerColorOf(pureDark, tokens),
                )
            }
        }
    }

    @Test
    fun `cardBorderOf omits border only for tonal-elevation-only styles on opaque non-pure-black surfaces`() {
        ThemeStyle.entries.forEach { style ->
            val tokens = styleTokensOf(style)
            val light = colorSchemeOf(style, dark = false)
            val dark = colorSchemeOf(style, dark = true)
            if (tokens.useTonalElevationOnly) {
                assertNull("Expected borderless light card for $style", cardBorderOf(light, tokens))
                assertNull("Expected borderless dark card for $style", cardBorderOf(dark, tokens))
                assertNotNull("Expected glass fallback border for $style", cardBorderOf(light.toGlass(), tokens))
            } else {
                assertNotNull("Expected bordered light card for $style", cardBorderOf(light, tokens))
                assertNotNull("Expected bordered dark card for $style", cardBorderOf(dark, tokens))
            }
        }
    }

    @Test
    fun `toGlass keeps background transparent and applies surfaceAlpha across all presets`() {
        ThemeStyle.entries.forEach { style ->
            listOf(false, true).forEach { dark ->
                val glass = colorSchemeOf(style, dark = dark).toGlass(0.75f)
                assertEquals(Color.Transparent, glass.background)
                assertEquals(0.75f, glass.surface.alpha, 0.001f)
                assertEquals(0.75f, glass.surfaceContainer.alpha, 0.001f)
                assertEquals(1f, glass.onSurface.alpha, 0.001f)
            }
        }
    }

    @Test
    fun `paletteOf returns valid opaque contrasting semantic tones for every preset`() {
        ThemeStyle.entries.forEach { style ->
            listOf(false, true).forEach { dark ->
                val palette = paletteOf(style, dark)
                val tones = listOf(palette.success, palette.warning, palette.info, palette.violet, palette.neutral)
                tones.forEach { tone ->
                    assertNotEquals(Color.Unspecified, tone.content)
                    assertNotEquals(Color.Unspecified, tone.container)
                    assertEquals(1f, tone.content.alpha, 0.001f)
                    assertEquals(1f, tone.container.alpha, 0.001f)
                    assertNotEquals("content and container must differ for $style dark=$dark", tone.content, tone.container)
                }
                assertNotEquals(Color.Unspecified, palette.switchOff)
                assertEquals(1f, palette.switchOff.alpha, 0.001f)
                assertEquals(4, palette.accents.size)
            }
        }
    }

    @Test
    fun `styleTokensOf exposes valid positive geometry and damped physical motion bounds`() {
        ThemeStyle.entries.forEach { style ->
            val tokens = styleTokensOf(style)
            assertTrue("card radius > 0 for $style", tokens.radii.card > 0.dp)
            assertTrue("button radius > 0 for $style", tokens.radii.button > 0.dp)
            assertTrue("inner radius > 0 for $style", tokens.radii.inner > 0.dp)
            assertTrue("segment radius > 0 for $style", tokens.radii.segment > 0.dp)
            assertTrue("large radius > 0 for $style", tokens.radii.large > 0.dp)
            assertTrue("navPill radius > 0 for $style", tokens.radii.navPill > 0.dp)
            assertTrue("cardPaddingHorizontal > 0 for $style", tokens.cardPaddingHorizontal > 0.dp)
            assertTrue("cardPaddingVertical > 0 for $style", tokens.cardPaddingVertical > 0.dp)
            assertTrue("sectionSpacing > 0 for $style", tokens.sectionSpacing > 0.dp)
            assertTrue("pressScale out of range for $style: ${tokens.pressScale}", tokens.pressScale in 0.94f..1.0f)
            assertTrue("springDamping out of range for $style: ${tokens.springDamping}", tokens.springDamping in 0.7f..1.0f)
            assertTrue("springStiffness > 0 for $style", tokens.springStiffness > 0f)

            val spring = MaaMotion.styleSpring<Float>(tokens)
            assertEquals(tokens.springDamping, spring.dampingRatio, 0.0001f)
            assertEquals(tokens.springStiffness, spring.stiffness, 0.0001f)
        }

        assertEquals(MaaNavBarStyle.CLASSIC_FLAT, styleTokensOf(ThemeStyle.DEFAULT).navBarStyle)
        assertEquals(MaaNavBarStyle.CLASSIC_FLAT, styleTokensOf(ThemeStyle.SEMI_DESIGN).navBarStyle)
        assertEquals(MaaNavBarStyle.FLOATING_CAPSULE, styleTokensOf(ThemeStyle.APPLE_HIG).navBarStyle)
        assertEquals(MaaNavBarStyle.EXPRESSIVE_PILL, styleTokensOf(ThemeStyle.MATERIAL_EXPRESSIVE).navBarStyle)
        assertEquals(MaaNavBarStyle.HAIRLINE_CONSOLE, styleTokensOf(ThemeStyle.LINEAR_STUDIO).navBarStyle)

        assertTrue(styleTokensOf(ThemeStyle.MATERIAL_EXPRESSIVE).useTonalElevationOnly)
        assertEquals(0.dp, styleTokensOf(ThemeStyle.MATERIAL_EXPRESSIVE).cardBorderWidth)
        assertFalse(styleTokensOf(ThemeStyle.DEFAULT).useTonalElevationOnly)
        assertTrue(styleTokensOf(ThemeStyle.LINEAR_STUDIO).useTabularFigures)
    }

    @Test
    fun `parseThemeStyle accepts legacy and flagship values and falls back to DEFAULT`() {
        assertEquals(ThemeStyle.DEFAULT, parseThemeStyle("DEFAULT"))
        assertEquals(ThemeStyle.SEMI_DESIGN, parseThemeStyle("SEMI_DESIGN"))
        assertEquals(ThemeStyle.APPLE_HIG, parseThemeStyle("APPLE_HIG"))
        assertEquals(ThemeStyle.MATERIAL_EXPRESSIVE, parseThemeStyle("MATERIAL_EXPRESSIVE"))
        assertEquals(ThemeStyle.LINEAR_STUDIO, parseThemeStyle("LINEAR_STUDIO"))
        assertEquals(ThemeStyle.APPLE_HIG, parseThemeStyle("  APPLE_HIG  "))

        assertEquals(ThemeStyle.DEFAULT, parseThemeStyle(""))
        assertEquals(ThemeStyle.DEFAULT, parseThemeStyle("   "))
        assertEquals(ThemeStyle.DEFAULT, parseThemeStyle("UNKNOWN_STYLE"))
        assertEquals(ThemeStyle.DEFAULT, parseThemeStyle("apple_hig"))
        assertEquals(ThemeStyle.DEFAULT, parseThemeStyle("MATERIAL_YOU"))
    }

    @Test
    fun `typographyOf enables tabular figures for LINEAR_STUDIO and preserves valid scales`() {
        val linear = typographyOf(ThemeStyle.LINEAR_STUDIO)
        listOf(
            linear.displayLarge,
            linear.headlineMedium,
            linear.titleMedium,
            linear.titleSmall,
            linear.bodyLarge,
            linear.bodyMedium,
            linear.bodySmall,
            linear.labelLarge,
            linear.labelMedium,
            linear.labelSmall,
        ).forEach { style ->
            assertEquals("tnum", style.fontFeatureSettings)
        }

        assertEquals(Typography, typographyOf(ThemeStyle.DEFAULT))
        assertEquals(Typography, typographyOf(ThemeStyle.SEMI_DESIGN))
        ThemeStyle.entries.forEach { preset ->
            val typo = typographyOf(preset)
            assertTrue(typo.headlineMedium.fontSize.value > 0f)
            assertTrue(typo.bodyMedium.fontSize.value > 0f)
            assertTrue(typo.labelSmall.fontSize.value > 0f)
        }
    }
}
