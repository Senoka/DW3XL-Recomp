
// ---- Added for DW3XL-Recomp: the Direct3D 12 objects behind the library's own, for DLSS.
// All three are borrowed (no reference is added) and null when the device runs on something other than Direct3D 12.

#[no_mangle]
pub unsafe extern "C" fn wgpuDeviceGetD3D12Device(device: native::WGPUDevice) -> *mut c_void {
    #[cfg(all(target_os = "windows", feature = "dx12"))]
    {
        let device = device.as_ref().expect("invalid device");
        if let Some(d) = device.context.device_as_hal::<hal::api::Dx12>(device.id) {
            return std::mem::transmute_copy(d.raw_device());
        }
    }
    let _ = device;
    std::ptr::null_mut()
}

#[no_mangle]
pub unsafe extern "C" fn wgpuDeviceGetD3D12Queue(device: native::WGPUDevice) -> *mut c_void {
    #[cfg(all(target_os = "windows", feature = "dx12"))]
    {
        let device = device.as_ref().expect("invalid device");
        if let Some(d) = device.context.device_as_hal::<hal::api::Dx12>(device.id) {
            return std::mem::transmute_copy(d.raw_queue());
        }
    }
    let _ = device;
    std::ptr::null_mut()
}

#[no_mangle]
pub unsafe extern "C" fn wgpuTextureGetD3D12Resource(texture: native::WGPUTexture) -> *mut c_void {
    #[cfg(all(target_os = "windows", feature = "dx12"))]
    {
        let texture = texture.as_ref().expect("invalid texture");
        if let Some(t) = texture.context.texture_as_hal::<hal::api::Dx12>(texture.id) {
            return std::mem::transmute_copy(t.raw_resource());
        }
    }
    let _ = texture;
    std::ptr::null_mut()
}
