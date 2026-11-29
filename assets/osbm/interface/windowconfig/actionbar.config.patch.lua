-- Enlarge the hotbar for touch screens and let the engine fit it into the
-- top band beside the player HUD. Both use the pane's render scale (see
-- ActionBar::update) rather than resampled art, so pixels stay uniform.
function patch(config)
  config.osbmRenderScale = 1.25
  config.osbmResponsive = true
  return config
end
