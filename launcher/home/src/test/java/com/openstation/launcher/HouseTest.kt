package com.openstation.launcher

import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class HouseTest {
    private fun cap(type: String, instance: String, value: Any? = null) =
        JSONObject().put("type", "devices.capabilities.$type").put("instance", instance).put("value", value)

    private fun record(type: String = "light") = JSONObject()
        .put("name", "Свет").put("id", "sample-1").put("type", "devices.types.$type")
        .put("roomId", "a").put("supportsOnOff", true).put("hasOn", true).put("on", true)

    private fun inventory(entry: JSONObject) = JSONObject().put("source", "native").put("tokenSet", false)
        .put("ok", true).put("enabled", true).put("configured", true).put("devices", JSONArray().put(entry))
        .put("rooms", JSONArray().put(JSONObject().put("id", "a").put("name", "Зал")))

    @Test fun nativeWorksWithoutTokenAndPreservesUnknownValues() {
        val raw = record().put("hasOn", false).put("on", false)
        val home = HouseSnapshot.parse(inventory(raw))!!
        assertTrue(home.native && home.connected)
        val lamp = home.devices.single()
        assertEquals("Зал", lamp.roomName)
        assertNull(lamp.power)
        assertEquals("Нет данных", lamp.summary)
        assertFalse(lamp.requiresConfirmation(lamp.controls.single()))
    }

    @Test fun nativeFailureCannotBecomePairingPrompt() {
        val reply = inventory(record()).put("ok", false).put("configured", false)
        assertNull(HouseSnapshot.parse(reply))
        assertFalse(HouseSnapshot.parse(JSONObject().put("configured", false))!!.connected)
        assertNull(HouseSnapshot.parse(null))
        assertNull(HouseSnapshot.parse(JSONObject().put("ok", true)))
    }

    @Test fun cameraAndSensitiveControlsAreNotExported() {
        val camera = record("camera")
        assertTrue(HouseSnapshot.parse(inventory(camera))!!.devices.isEmpty())
        val field = cap("on_off", "on", true)
        val home = HouseSnapshot.parse(inventory(record().put("capabilities", JSONArray().put(field)).put("readOnly", true)))!!
        val device = home.devices.single()
        assertNull(device.action(device.controls.single(), false))
    }

    @Test fun noInferredNativePowerOrDisabledWrites() {
        val device = record().put("capabilities", JSONArray().put(cap("on_off", "on", true)))
        device.remove("supportsOnOff")
        val missing = HouseSnapshot.parse(inventory(device))!!.devices.single()
        assertNull(missing.action(missing.controls.single(), true))
        val offline = HouseSnapshot.parse(inventory(record().put("state", "offline")))!!.devices.single()
        assertNull(offline.action(offline.controls.single(), false))
        val untrusted = record().put("id", "id/other")
        assertTrue(HouseSnapshot.parse(inventory(untrusted))!!.devices.isEmpty())
    }

    @Test fun deviceGroupAndSafetyAreExplicit() {
        val group = record().put("id","group_a").put("deviceIds", JSONArray().put("sample-1"))
        val inventory = inventory(record("socket")).put("groups", JSONArray().put(group))
        val home = HouseSnapshot.parse(inventory)!!
        val fixture = home.devices.first()
        val target = home.groups.first()
        assertTrue(fixture.requiresConfirmation(fixture.controls.single()))
        assertTrue(target.requiresConfirmation(target.controls.single()))
        val action = target.action(target.controls.single(), false)!!
        assertEquals("group_a", action.getString("groupId"))
        assertFalse(action.has("deviceId"))
        assertFalse(action.getBoolean("value"))
        val socketAction = fixture.action(fixture.controls.single(), false)!!
        assertEquals("sample-1", socketAction.getString("deviceId"))
        assertFalse(socketAction.has("groupId"))
        assertNull(fixture.action(fixture.controls.single(), "false"))
    }

    @Test fun advertisedBoundsAndStepAreRequired() {
        val raw = cap("range", "temperature", 22.0).put("min", 5.0).put("max", 31.0).put("precision", 0.5)
        val field = HouseField.parse(raw, record(), false)!!
        assertEquals(22.5, field.range!!.shift(22.0, 1), 0.001)
        assertEquals(5.0, field.range.shift(5.0, -1), 0.001)
        assertTrue(field.permits(23.5))
        assertFalse(field.permits(100))
        assertFalse(field.permits(21.3))
        assertFalse(field.permits(Double.NaN))
        assertFalse(HouseField.parse(raw.put("randomAccess", false), record(), false)!!.permits(21.0))
        assertFalse(HouseField.parse(cap("range", "temperature"), record(), false)!!.permits(25))
    }

    @Test fun modeColorAndSensorValidation() {
        val mode = HouseField.parse(cap("mode", "thermostat").put("modes", JSONArray().put("cool")), record(), false)!!
        assertTrue(mode.permits("cool"))
        assertFalse(mode.permits("heat"))
        val color = HouseField.parse(cap("color_setting", "rgb"), record(), false)!!
        assertTrue(color.permits(0xffcc11))
        assertFalse(color.permits(-1))
        val sensor = HouseField.parse(JSONObject().put("type","devices.properties.float")
            .put("instance","temperature").put("value", -4.5), record(), true)!!
        assertEquals("−4,5 °C", sensor.describe())
        assertFalse(sensor.permits(-2.0))
    }

    @Test fun nativeReadingOnlySendsIdAndExactInstance() {
        for ((type, expected) in listOf("light" to "brightness", "thermostat.ac" to "temperature")) {
            val row = record(type).put("state", "online").put("on", false)
            val device = HouseSnapshot.parse(inventory(row))!!.devices.single()
            val body = device.readingRequest()!!
            assertEquals(2, body.length())
            assertEquals("sample-1", body.getString("device_id"))
            assertEquals(expected, body.getString("instance"))
            assertFalse(body.has("value"))
            assertEquals(listOf("on"), device.controls.map { it.instance })
            assertEquals(false, device.power)
        }
    }

    @Test fun manualReadingRequiresOnlineNativeIndividualDeviceWithExplicitPowerSupport() {
        fun online(type: String = "light") = record(type).put("state", "online")
        for (row in listOf(record(), online().put("state", "unknown"), online().put("state", "offline"),
            online("light.strip"), online("thermostat"), online("socket"), online().put("readOnly", true),
            online().put("supportsOnOff", false), online().put("supportsOnOff", "true"),
            online().apply { remove("supportsOnOff") }.put("capabilities", JSONArray().put(cap("on_off", "on", true))))) {
            val device = HouseSnapshot.parse(inventory(row))!!.devices.single()
            assertNull(device.reading)
            assertNull(device.readingRequest())
        }
        val group = online("thermostat.ac").put("id", "group-a")
        val response = inventory(online()).put("groups", JSONArray().put(group))
        assertNull(HouseSnapshot.parse(response)!!.groups.single().readingRequest())
        assertNull(HouseSnapshot.parse(response.put("source", "cloud"))!!.devices.single().readingRequest())
    }

    @Test fun readingsValidateUnitAndNeverReplaceAnAcSetpoint() {
        fun answer(value: Any, unit: String = "unit.percent") =
            JSONObject().put("ok", true).put("value", value).put("unit", unit)
        val light = HouseReading.LIGHT
        assertEquals("0 %", light.describe(answer(0)))
        assertEquals("72 %", light.describe(answer(72)))
        assertEquals("100 %", light.describe(answer(100)))
        for (bad in listOf(null, answer(-1), answer(101), answer("50"), answer(true), answer(50, "unit.kelvin"),
            answer(50).put("ok", false), answer(50).put("httpError", true), answer(50).put("error", "failed"),
            answer(50).apply { remove("ok") }, answer(50).apply { remove("unit") }, answer(50).apply { remove("value") })) {
            assertNull(light.describe(bad))
        }
        val row = record("thermostat.ac").put("state", "online").put("supportsTemp", true).put("targetTemp", 24)
        val device = HouseSnapshot.parse(inventory(row))!!.devices.single()
        val reading = device.reading!!
        assertEquals("Температура", reading.label)
        assertEquals("21,5 °C", reading.describe(answer(21.5, "unit.temperature.celsius")))
        assertNull(reading.describe(answer(21.5)))
        assertEquals("24 °C", device.controls.single { it.instance == "temperature" }.describe())
    }

    @Test fun noUnsupportedOrInactiveScenarios() {
        val list = JSONArray().put(JSONObject().put("id", "disabled").put("name", "Тест").put("is_active", false))
            .put(JSONObject().put("id", "unsafe/path").put("name","Тест"))
            .put(JSONObject().put("id", "enabled").put("name","Свет"))
        val home = HouseSnapshot.parse(inventory(record()).put("scenarios", list))!!
        assertEquals(listOf(HouseScene("enabled","Свет")), home.scenes)
    }
}
