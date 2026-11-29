-- Enlarge the player HUD for touch screens. The engine applies this as a
-- render scale (pixel-aligned to the interface scale) instead of resampling
-- the art, which would draw fractional factors with uneven pixels.
function patch(config)
  config.osbmRenderScale = 1.5
  return config
end
