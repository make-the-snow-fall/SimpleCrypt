package io.github.make_the_snow_fall.snowvault

import android.app.Activity
import android.content.Context
import android.content.res.Configuration
import android.os.Build
import android.os.LocaleList
import android.app.LocaleManager
import java.util.Locale

/**
 * Uses Android per-app locales on Android 13+ and a localized activity context
 * on older supported Android versions.
 */
internal object AppLanguageManager {
    private const val PREFERENCES_NAME = "vera_settings"
    private const val LANGUAGE_KEY = "app_language"

    fun currentLanguageTag(context: Context): String {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            val locales = context.getSystemService(LocaleManager::class.java).applicationLocales
            return if (locales.isEmpty) "" else locales[0].toLanguageTag()
        }
        return preferences(context).getString(LANGUAGE_KEY, "").orEmpty()
    }

    fun wrapBaseContext(context: Context): Context = localizedContext(context)

    fun localizedContext(context: Context): Context {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) return context
        val languageTag = currentLanguageTag(context)
        if (languageTag.isBlank()) return context

        val locale = Locale.forLanguageTag(languageTag)
        val configuration = Configuration(context.resources.configuration)
        configuration.setLocale(locale)
        configuration.setLayoutDirection(locale)
        return context.createConfigurationContext(configuration)
    }

    fun setLanguage(context: Context, languageTag: String) {
        if (currentLanguageTag(context) == languageTag) return
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            val localeManager = context.getSystemService(LocaleManager::class.java)
            localeManager.applicationLocales = if (languageTag.isBlank()) {
                LocaleList.getEmptyLocaleList()
            } else {
                LocaleList.forLanguageTags(languageTag)
            }
        } else {
            preferences(context).edit().putString(LANGUAGE_KEY, languageTag).apply()
            (context as? Activity)?.recreate()
        }
    }

    private fun preferences(context: Context) =
        context.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)
}