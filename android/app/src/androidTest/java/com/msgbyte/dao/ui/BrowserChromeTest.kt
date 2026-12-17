package com.msgbyte.dao.ui

import android.content.Context
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.mutableStateOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.toPixelMap
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.test.SemanticsMatcher
import androidx.compose.ui.test.assert
import androidx.compose.ui.test.assertCountEquals
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsNotSelected
import androidx.compose.ui.test.assertIsSelected
import androidx.compose.ui.test.captureToImage
import androidx.compose.ui.test.hasAnyDescendant
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.core.app.ApplicationProvider
import com.msgbyte.dao.R
import com.msgbyte.dao.browser.ActiveDownloadSummary
import com.msgbyte.dao.browser.SiteSecurityDetails
import com.msgbyte.dao.browser.SiteSecurityState
import com.msgbyte.dao.ui.theme.DaoTheme
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class BrowserChromeTest {
    @get:Rule
    val composeRule = createComposeRule()
    private val context = ApplicationProvider.getApplicationContext<Context>()

    @Test
    fun activeDownloadsUpdateTheMenuAndDrawerWithoutMovingTheAddressBar() {
        val downloads = mutableStateOf(ActiveDownloadSummary())
        var menuClicks = 0
        var downloadClicks = 0
        composeRule.setContent {
            DaoTheme {
                Column {
                    AddressBar(
                        url = "https://example.com",
                        isSecure = true,
                        privateBrowsing = false,
                        tabCount = 1,
                        loading = false,
                        progress = 0,
                        onSecurityClick = {},
                        onAddressClick = {},
                        onTabs = {},
                        onMenu = { menuClicks++ },
                        activeDownloads = downloads.value,
                    )
                    BrowserMenuItems(
                        activeDownloads = downloads.value,
                        darkTheme = false,
                        onDarkThemeChange = {},
                        onScan = {},
                        onOpen = { if (it == BrowserDestination.Downloads) downloadClicks++ },
                    )
                }
            }
        }
        val menu = composeRule.onNodeWithContentDescription(context.getString(R.string.menu))
        val drawerItem = composeRule.onNodeWithText(context.getString(R.string.downloads))
        val address = composeRule.onNodeWithTag(BROWSER_CONTROLS_TEST_TAG)
        val idleBounds = address.fetchSemanticsNode().boundsInRoot
        val idleImage = address.captureToImage()
        menu.assert(SemanticsMatcher.keyNotDefined(SemanticsProperties.StateDescription))
        drawerItem.assert(SemanticsMatcher.keyNotDefined(SemanticsProperties.StateDescription))

        composeRule.runOnIdle { downloads.value = ActiveDownloadSummary(2, 0.25f) }

        val downloading = SemanticsMatcher.expectValue(
            SemanticsProperties.StateDescription,
            context.getString(R.string.active_download_count, 2),
        )
        val quarter = SemanticsMatcher.expectValue(
            SemanticsProperties.ProgressBarRangeInfo,
            ProgressBarRangeInfo(0.25f, 0f..1f),
        )
        menu.assertIsDisplayed().assert(downloading).assert(hasAnyDescendant(quarter))
        drawerItem.assertIsDisplayed().assert(downloading).assert(hasAnyDescendant(quarter))
        assertEquals(idleBounds, address.fetchSemanticsNode().boundsInRoot)
        assertTrue(imagesDiffer(idleImage, address.captureToImage()))

        val quarterImage = drawerItem.captureToImage()
        composeRule.runOnIdle { downloads.value = ActiveDownloadSummary(2, 0.75f) }
        assertTrue(
            "The drawer ring must advance even when the count stays the same",
            imagesDiffer(quarterImage, drawerItem.captureToImage()),
        )

        composeRule.runOnIdle {
            downloads.value = ActiveDownloadSummary(1)
        }

        val oneDownload = SemanticsMatcher.expectValue(
            SemanticsProperties.StateDescription,
            context.getString(R.string.active_download_count, 1),
        )
        val indeterminate = SemanticsMatcher.expectValue(
            SemanticsProperties.ProgressBarRangeInfo,
            ProgressBarRangeInfo.Indeterminate,
        )
        menu.assert(oneDownload).assert(hasAnyDescendant(indeterminate))
        drawerItem.assert(oneDownload).assert(hasAnyDescendant(indeterminate))

        composeRule.runOnIdle { downloads.value = ActiveDownloadSummary() }

        menu.assert(SemanticsMatcher.keyNotDefined(SemanticsProperties.StateDescription))
        drawerItem.assert(SemanticsMatcher.keyNotDefined(SemanticsProperties.StateDescription))
        composeRule.onAllNodes(SemanticsMatcher.keyIsDefined(SemanticsProperties.ProgressBarRangeInfo))
            .assertCountEquals(0)
        assertTrue(!imagesDiffer(idleImage, address.captureToImage()))

        // Click after pixel checks so native ripple animations cannot change the screenshots.
        composeRule.runOnIdle { downloads.value = ActiveDownloadSummary(2, 0.5f) }
        menu.performClick()
        drawerItem.performClick()
        composeRule.runOnIdle {
            assertEquals(1, menuClicks)
            assertEquals(1, downloadClicks)
        }
    }

    @Test
    fun loadingProgressChangesOnlyTheAddressBackground() {
        val loading = mutableStateOf(false)

        composeRule.setContent {
            DaoTheme {
                Column(Modifier.fillMaxSize()) {
                    AddressBar(
                        url = "about:blank",
                        isSecure = false,
                        privateBrowsing = false,
                        tabCount = 3,
                        loading = loading.value,
                        progress = 50,
                        onSecurityClick = {},
                        onAddressClick = {},
                        onTabs = {},
                        onMenu = {},
                    )
                    Box(Modifier.fillMaxSize().testTag(CONTENT_TEST_TAG))
                }
            }
        }
        composeRule.waitForIdle()

        val idleAddressBounds = composeRule.onNodeWithTag(BROWSER_CONTROLS_TEST_TAG)
            .fetchSemanticsNode().boundsInRoot
        val idleContentBounds = composeRule.onNodeWithTag(CONTENT_TEST_TAG)
            .fetchSemanticsNode().boundsInRoot
        val idleAddress = composeRule.onNodeWithTag(BROWSER_CONTROLS_TEST_TAG).captureToImage()

        composeRule.runOnIdle { loading.value = true }
        composeRule.mainClock.advanceTimeBy(250)
        composeRule.waitForIdle()

        val loadingAddressBounds = composeRule.onNodeWithTag(BROWSER_CONTROLS_TEST_TAG)
            .fetchSemanticsNode().boundsInRoot
        val loadingContentBounds = composeRule.onNodeWithTag(CONTENT_TEST_TAG)
            .fetchSemanticsNode().boundsInRoot
        val loadingAddress = composeRule.onNodeWithTag(BROWSER_CONTROLS_TEST_TAG).captureToImage()

        assertEquals(idleAddressBounds, loadingAddressBounds)
        assertEquals(idleContentBounds, loadingContentBounds)
        assertTrue("Loading must paint inside the address bar", imagesDiffer(idleAddress, loadingAddress))
    }

    @Test
    fun securityIconUsesAnIndependentAddressBarAction() {
        var securityClicks = 0
        var addressClicks = 0
        composeRule.setContent {
            DaoTheme {
                AddressBar(
                    url = "https://example.com/path",
                    isSecure = true,
                    privateBrowsing = false,
                    tabCount = 1,
                    loading = false,
                    progress = 0,
                    onSecurityClick = { securityClicks++ },
                    onAddressClick = { addressClicks++ },
                    onTabs = {},
                    onMenu = {},
                )
            }
        }

        composeRule.onNodeWithContentDescription(context.getString(R.string.secure_connection)).performClick()

        composeRule.runOnIdle {
            assertEquals(1, securityClicks)
            assertEquals(0, addressClicks)
        }
    }

    @Test
    fun addressStatesThePrivateModeOnlyInPrivateBrowsing() {
        val privateBrowsing = mutableStateOf(false)
        composeRule.setContent {
            DaoTheme {
                AddressBar(
                    url = "https://example.com/path",
                    isSecure = true,
                    privateBrowsing = privateBrowsing.value,
                    tabCount = 1,
                    loading = false,
                    progress = 0,
                    onSecurityClick = {},
                    onAddressClick = {},
                    onTabs = {},
                    onMenu = {},
                )
            }
        }
        val address = composeRule.onNodeWithText("example.com", substring = true)

        address.assert(SemanticsMatcher.keyNotDefined(SemanticsProperties.StateDescription))

        composeRule.runOnIdle { privateBrowsing.value = true }

        address.assert(
            SemanticsMatcher.expectValue(
                SemanticsProperties.StateDescription,
                context.getString(R.string.browsing_mode_private),
            ),
        )
    }

    @Test
    fun securityRippleCarrierStaysInsideTheAddressBar() {
        composeRule.setContent {
            DaoTheme {
                AddressBar(
                    url = "https://example.com",
                    isSecure = true,
                    privateBrowsing = false,
                    tabCount = 1,
                    loading = false,
                    progress = 0,
                    onSecurityClick = {},
                    onAddressClick = {},
                    onTabs = {},
                    onMenu = {},
                )
            }
        }

        val addressBounds = composeRule.onNodeWithTag(BROWSER_CONTROLS_TEST_TAG)
            .fetchSemanticsNode().boundsInRoot
        val rippleBounds = composeRule.onNodeWithTag(SECURITY_RIPPLE_TEST_TAG, useUnmergedTree = true)
            .fetchSemanticsNode().boundsInRoot

        assertEquals(rippleBounds.width, rippleBounds.height, 0.5f)
        assertTrue(rippleBounds.height < addressBounds.height * 0.6f)
    }

    @Test
    fun secureBottomSheetDisplaysRealCertificateRows() {
        val details = SiteSecurityDetails(
            host = "www.example.com",
            state = SiteSecurityState.SECURE,
            subject = "example.com",
            issuer = "Example CA",
            validFrom = "Jan 1, 2026, 12:00:00 AM",
            validUntil = "Jan 1, 2027, 12:00:00 AM",
            serialNumber = "FF",
            sha256Fingerprint = "03:90:58:C6",
        )
        composeRule.setContent {
            DaoTheme {
                SiteSecurityBottomSheet(details = details, onDismiss = {})
            }
        }

        composeRule.onNodeWithText("www.example.com", useUnmergedTree = true).assertIsDisplayed()
        composeRule.onNodeWithText(context.getString(R.string.connection_is_secure)).assertIsDisplayed()
        composeRule.onNodeWithText("Example CA").assertIsDisplayed()
        composeRule.onNodeWithText("Jan 1, 2027, 12:00:00 AM").fetchSemanticsNode()
        composeRule.onNodeWithText("FF").fetchSemanticsNode()
        composeRule.onNodeWithText("03:90:58:C6").fetchSemanticsNode()
    }

    @Test
    fun bookmarkTileChangesFromOutlinedToFilledSelectedState() {
        val bookmarked = mutableStateOf(false)
        composeRule.setContent {
            DaoTheme {
                DrawerBookmarkTile(
                    isBookmarked = bookmarked.value,
                    onToggleBookmark = { bookmarked.value = !bookmarked.value },
                )
            }
        }

        composeRule.onNodeWithTag(BOOKMARK_DRAWER_TILE_TEST_TAG).assertIsNotSelected()
        val outlined = composeRule.onNodeWithTag(
            BOOKMARK_DRAWER_ICON_TEST_TAG,
            useUnmergedTree = true,
        ).captureToImage()

        composeRule.onNodeWithTag(BOOKMARK_DRAWER_TILE_TEST_TAG).performClick()

        composeRule.onNodeWithTag(BOOKMARK_DRAWER_TILE_TEST_TAG).assertIsSelected()
        val filled = composeRule.onNodeWithTag(
            BOOKMARK_DRAWER_ICON_TEST_TAG,
            useUnmergedTree = true,
        ).captureToImage()
        assertTrue(
            "Bookmark icon must visibly change when selected",
            imagesDiffer(outlined, filled),
        )
    }

    private fun imagesDiffer(first: ImageBitmap, second: ImageBitmap): Boolean {
        if (first.width != second.width || first.height != second.height) return true
        val firstPixels = first.toPixelMap()
        val secondPixels = second.toPixelMap()
        return (0 until first.height).any { y ->
            (0 until first.width).any { x -> firstPixels[x, y] != secondPixels[x, y] }
        }
    }

    private companion object {
        const val CONTENT_TEST_TAG = "browser-chrome-test-content"
    }
}
