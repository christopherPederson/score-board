import os

Import("env")

# Pull the ST USB device library (core + CDC class) out of the stm32cube framework
# package. The port-specific glue (usbd_conf, usbd_desc, usbd_cdc_if) lives in src/.
fw = env.PioPlatform().get_package_dir("framework-stm32cubel4")
usb = os.path.join(fw, "Middlewares", "ST", "STM32_USB_Device_Library")

env.Append(CPPPATH=[
    os.path.join(usb, "Core", "Inc"),
    os.path.join(usb, "Class", "CDC", "Inc"),
])

env.BuildSources(
    os.path.join("$BUILD_DIR", "USBDeviceCore"),
    os.path.join(usb, "Core", "Src"),
    src_filter="-<*> +<usbd_core.c> +<usbd_ctlreq.c> +<usbd_ioreq.c>",
)
env.BuildSources(
    os.path.join("$BUILD_DIR", "USBDeviceCDC"),
    os.path.join(usb, "Class", "CDC", "Src"),
    src_filter="-<*> +<usbd_cdc.c>",
)
